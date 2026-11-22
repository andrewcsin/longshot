//! The AArch64 decoder: one 32-bit instruction word to an [`Insn`], the typed form the lifter's semantics lower.
//!
//! It decodes what the Switch 2's CPU (Cortex-A78C) runs at EL0: Armv8.2-A with LSE, RCpc, FlagM, PAuth and CRC32. A word
//! that architecture leaves unallocated, or that needs a feature the A78C lacks (MTE, SB, RCpc-immo, MOPS, LS64,
//! AltNZCV, SVE), decodes to `None`. The Advanced SIMD and floating-point data-processing group and the SIMD structure
//! loads and stores decode to [`Insn::Simd`] for now (their fields come with the float and vector semantics): they are
//! not branches, so discovery needs nothing more of them.
//!
//! [`print`] writes an instruction the way LLVM's disassembler does with `-M no-aliases`, so that the decoder can be
//! checked word for word against llvm-mc (`tests/llvm_mc.rs`).

mod bitmask;
mod decode;
pub mod print;

pub use bitmask::decode_bit_masks;
pub use decode::decode;

/// A general register number, 0 to 31. What 31 means (SP or the zero register) is the instruction's: each field says.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Reg(pub u8);

impl Reg {
    pub const SP_OR_ZR: Reg = Reg(31);
    pub fn is_31(self) -> bool {
        self.0 == 31
    }
}

/// A condition (the 4-bit field of B.cond, CSEL, CCMP).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Cond(pub u8);

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Shift {
    Lsl,
    Lsr,
    Asr,
    Ror,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Extend {
    Uxtb,
    Uxth,
    Uxtw,
    Uxtx,
    Sxtb,
    Sxth,
    Sxtw,
    Sxtx,
}

impl Extend {
    pub fn from_option(option: u32) -> Extend {
        [Extend::Uxtb, Extend::Uxth, Extend::Uxtw, Extend::Uxtx, Extend::Sxtb, Extend::Sxth, Extend::Sxtw, Extend::Sxtx]
            [option as usize & 7]
    }
    /// Whether the register it extends is an X register (UXTX, SXTX) rather than a W one.
    pub fn is_64(self) -> bool {
        matches!(self, Extend::Uxtx | Extend::Sxtx)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum LogicOp {
    And,
    Bic,
    Orr,
    Orn,
    Eor,
    Eon,
    Ands,
    Bics,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum MoveOp {
    Movn,
    Movz,
    Movk,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum BitfieldOp {
    Sbfm,
    Bfm,
    Ubfm,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum CselOp {
    Csel,
    Csinc,
    Csinv,
    Csneg,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum DataProc1Op {
    Rbit,
    Rev16,
    /// REV32 on an X register; on a W register the same encoding is REV.
    Rev32,
    Rev,
    Clz,
    Cls,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum DataProc2Op {
    Udiv,
    Sdiv,
    Lslv,
    Lsrv,
    Asrv,
    Rorv,
    Pacga,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum DataProc3Op {
    Madd,
    Msub,
    Smaddl,
    Smsubl,
    Smulh,
    Umaddl,
    Umsubl,
    Umulh,
}

/// PAuth's key: A or B, for instructions (I) or data (D).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum PacKey {
    Ia,
    Ib,
    Da,
    Db,
}

/// PACIA and the rest (sign) or AUTIA and the rest (authenticate), with the modifier in a register or zero (`None`,
/// the Z forms).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct PacOp {
    pub auth: bool,
    pub key: PacKey,
}

/// What a branch to a register authenticates first (PAuth's BRAA, BLRAAZ, RETAA ...).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum BranchAuth {
    None,
    /// The modifier is zero (BRAAZ, BLRAAZ); `b` is the B key.
    Zero {
        b: bool,
    },
    /// The modifier is a register (BRAA, BLRAA).
    Reg {
        b: bool,
        rm: Reg,
    },
    /// The modifier is SP (RETAA, ERETAA).
    Sp {
        b: bool,
    },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum BranchRegOp {
    Br,
    Blr,
    Ret,
    Eret,
    Drps,
}

/// The size of a memory access: 1 << log2 bytes (0: a byte .. 4: a Q register's 16 bytes).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Size(pub u8);

impl Size {
    pub fn bytes(self) -> u32 {
        1 << self.0
    }
}

/// What a single-register load or store does with its register.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum LsKind {
    Store,
    /// Zero-extending load (for a W or X register of the access's size, or smaller: LDRB, LDRH into W).
    Load,
    /// Sign-extending load into a W register (`x64 = false`) or an X one.
    LoadSigned {
        x64: bool,
    },
    StoreFp,
    LoadFp,
    /// PRFM: the 5-bit prefetch operation (in the Rt field).
    Prefetch,
}

/// LDUR and the rest (`Unscaled`), LDTR and the rest (`Unprivileged`), or the plain forms.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum LsFlavour {
    Normal,
    Unscaled,
    Unprivileged,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Addr {
    /// [Rn, #imm] (scaled offsets are given in bytes).
    Offset { rn: Reg, imm: i64 },
    /// [Rn, #imm]!
    PreIndex { rn: Reg, imm: i64 },
    /// [Rn], #imm
    PostIndex { rn: Reg, imm: i64 },
    /// [Rn, Rm{, extend {#amount}}]; `shifted` is the S bit (the amount is the access size's log2 when set, else 0).
    RegOffset { rn: Reg, rm: Reg, extend: Extend, shifted: bool },
    /// PC + imm (a literal load), in bytes from the instruction.
    Literal { imm: i64 },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum PairKind {
    Store,
    Load,
    /// LDPSW.
    LoadSignedWord,
    StoreFp,
    LoadFp,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum AtomicOp {
    Add,
    Clr,
    Eor,
    Set,
    Smax,
    Smin,
    Umax,
    Umin,
    Swp,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Barrier {
    Dsb,
    Dmb,
    Isb,
}

/// A system register, as its op0:op1:CRn:CRm:op2 fields (the 16 bits MRS and MSR hold).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct SysReg(pub u16);

impl SysReg {
    pub const NZCV: SysReg = SysReg::new(3, 3, 4, 2, 0);
    pub const FPCR: SysReg = SysReg::new(3, 3, 4, 4, 0);
    pub const FPSR: SysReg = SysReg::new(3, 3, 4, 4, 1);
    pub const TPIDR_EL0: SysReg = SysReg::new(3, 3, 13, 0, 2);
    pub const TPIDRRO_EL0: SysReg = SysReg::new(3, 3, 13, 0, 3);
    pub const CNTVCT_EL0: SysReg = SysReg::new(3, 3, 14, 0, 2);
    pub const CNTFRQ_EL0: SysReg = SysReg::new(3, 3, 14, 0, 0);
    pub const fn new(op0: u16, op1: u16, crn: u16, crm: u16, op2: u16) -> SysReg {
        SysReg((op0 << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2)
    }
    pub fn fields(self) -> (u16, u16, u16, u16, u16) {
        let v = self.0;
        (v >> 14, (v >> 11) & 7, (v >> 7) & 15, (v >> 3) & 15, v & 7)
    }
}

/// One decoded instruction. Branch and literal offsets are in bytes from the instruction's own address. `sf` is true
/// for the 64-bit (X register) form.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Insn {
    // ---- data processing, immediate
    /// ADR (`page` false) or ADRP (`page` true: the offset is in bytes, a multiple of 4096 from the instruction's page).
    Adr {
        page: bool,
        rd: Reg,
        imm: i64,
    },
    /// ADD, ADDS, SUB, SUBS with a 12-bit immediate, shifted left 12 when `shift12`. Rd is SP unless `setflags`, Rn is SP.
    AddSubImm {
        sf: bool,
        sub: bool,
        setflags: bool,
        rd: Reg,
        rn: Reg,
        imm12: u16,
        shift12: bool,
    },
    /// AND, ORR, EOR, ANDS with a bitmask immediate (decoded). Rd is SP unless ANDS.
    LogicalImm {
        sf: bool,
        op: LogicOp,
        rd: Reg,
        rn: Reg,
        imm: u64,
    },
    MoveWide {
        sf: bool,
        op: MoveOp,
        rd: Reg,
        imm16: u16,
        hw: u8,
    },
    Bitfield {
        sf: bool,
        op: BitfieldOp,
        rd: Reg,
        rn: Reg,
        immr: u8,
        imms: u8,
    },
    Extr {
        sf: bool,
        rd: Reg,
        rn: Reg,
        rm: Reg,
        lsb: u8,
    },

    // ---- branches, exceptions, system
    /// B (`link` false) or BL.
    B {
        link: bool,
        offset: i64,
    },
    BCond {
        cond: Cond,
        offset: i64,
    },
    /// CBZ (`nonzero` false) or CBNZ.
    Cbz {
        sf: bool,
        nonzero: bool,
        rt: Reg,
        offset: i64,
    },
    /// TBZ (`nonzero` false) or TBNZ of bit `bit` of Rt.
    Tbz {
        nonzero: bool,
        rt: Reg,
        bit: u8,
        offset: i64,
    },
    BranchReg {
        op: BranchRegOp,
        rn: Reg,
        auth: BranchAuth,
    },
    Svc {
        imm: u16,
    },
    Hvc {
        imm: u16,
    },
    Smc {
        imm: u16,
    },
    Brk {
        imm: u16,
    },
    Hlt {
        imm: u16,
    },
    Dcps {
        level: u8,
        imm: u16,
    },
    Udf {
        imm: u16,
    },
    /// The hint space (NOP, YIELD, the PAuth hints, BTI, ...): CRm:op2.
    Hint {
        imm: u8,
    },
    Clrex {
        crm: u8,
    },
    Barrier {
        op: Barrier,
        crm: u8,
    },
    /// MSR (immediate): a PSTATE field (op1, op2) set from CRm. CFINV is op1 0, op2 0.
    Pstate {
        op1: u8,
        op2: u8,
        crm: u8,
    },
    /// SYS (`l` false) or SYSL.
    Sys {
        l: bool,
        op1: u8,
        crn: u8,
        crm: u8,
        op2: u8,
        rt: Reg,
    },
    Mrs {
        reg: SysReg,
        rt: Reg,
    },
    Msr {
        reg: SysReg,
        rt: Reg,
    },

    // ---- loads and stores
    LoadStore {
        kind: LsKind,
        flavour: LsFlavour,
        size: Size,
        rt: Reg,
        addr: Addr,
    },
    /// LDP, STP, LDNP, STNP, LDPSW: offsets in bytes.
    Pair {
        kind: PairKind,
        nontemporal: bool,
        size: Size,
        rt: Reg,
        rt2: Reg,
        addr: Addr,
    },
    /// LDXR, LDAXR, STXR, STLXR and their pair forms (`rt2`). `ordered` is the acquire or release (o0). Rs is the
    /// status register of a store.
    Exclusive {
        load: bool,
        ordered: bool,
        size: Size,
        rs: Reg,
        rt: Reg,
        rt2: Option<Reg>,
        rn: Reg,
    },
    /// LDAR, LDLAR, STLR, STLLR: `limited` for the LORegions forms (LDLAR, STLLR).
    Ordered {
        load: bool,
        limited: bool,
        size: Size,
        rt: Reg,
        rn: Reg,
    },
    /// LDAPR (RCpc).
    Ldapr {
        size: Size,
        rt: Reg,
        rn: Reg,
    },
    /// CAS (`pair` false: Rs, Rt the compare and new values) or CASP (Rs:Rs+1, Rt:Rt+1).
    Cas {
        pair: bool,
        size: Size,
        acquire: bool,
        release: bool,
        rs: Reg,
        rt: Reg,
        rn: Reg,
    },
    /// LSE's LDADD and the rest, and SWP: Rs the operand, Rt the old value.
    Atomic {
        op: AtomicOp,
        size: Size,
        acquire: bool,
        release: bool,
        rs: Reg,
        rt: Reg,
        rn: Reg,
    },
    /// LDRAA (`b` false) or LDRAB: Rn authenticated with the D key, then the offset (bytes), written back when
    /// `writeback`.
    LdrPac {
        b: bool,
        writeback: bool,
        rt: Reg,
        rn: Reg,
        imm: i64,
    },

    // ---- data processing, register
    LogicalReg {
        sf: bool,
        op: LogicOp,
        rd: Reg,
        rn: Reg,
        rm: Reg,
        shift: Shift,
        amount: u8,
    },
    /// ADD, ADDS, SUB, SUBS with a shifted register (never ROR).
    AddSubReg {
        sf: bool,
        sub: bool,
        setflags: bool,
        rd: Reg,
        rn: Reg,
        rm: Reg,
        shift: Shift,
        amount: u8,
    },
    /// ADD, ADDS, SUB, SUBS with an extended register. Rd is SP unless `setflags`, Rn is SP.
    AddSubExt {
        sf: bool,
        sub: bool,
        setflags: bool,
        rd: Reg,
        rn: Reg,
        rm: Reg,
        extend: Extend,
        amount: u8,
    },
    /// ADC, ADCS, SBC, SBCS.
    AddSubCarry {
        sf: bool,
        sub: bool,
        setflags: bool,
        rd: Reg,
        rn: Reg,
        rm: Reg,
    },
    /// RMIF (FlagM).
    Rmif {
        rn: Reg,
        shift: u8,
        mask: u8,
    },
    /// SETF8 (`sixteen` false) or SETF16 (FlagM).
    Setf {
        sixteen: bool,
        rn: Reg,
    },
    /// CCMP (`negate` false) or CCMN, with a register or a 5-bit immediate.
    CondCompare {
        sf: bool,
        negate: bool,
        rn: Reg,
        rhs: CmpRhs,
        nzcv: u8,
        cond: Cond,
    },
    CondSelect {
        sf: bool,
        op: CselOp,
        rd: Reg,
        rn: Reg,
        rm: Reg,
        cond: Cond,
    },
    DataProc1 {
        sf: bool,
        op: DataProc1Op,
        rd: Reg,
        rn: Reg,
    },
    DataProc2 {
        sf: bool,
        op: DataProc2Op,
        rd: Reg,
        rn: Reg,
        rm: Reg,
    },
    /// CRC32B ... CRC32X, CRC32CB ... CRC32CX: `size` is the data's (Rm's) size.
    Crc32 {
        castagnoli: bool,
        size: Size,
        rd: Reg,
        rn: Reg,
        rm: Reg,
    },
    /// PACIA ... AUTDB on Rd with the modifier Rn (`None`: the Z forms, a zero modifier).
    Pac {
        op: PacOp,
        rd: Reg,
        rn: Option<Reg>,
    },
    /// XPACI (`data` false) or XPACD.
    Xpac {
        data: bool,
        rd: Reg,
    },
    DataProc3 {
        sf: bool,
        op: DataProc3Op,
        rd: Reg,
        rn: Reg,
        rm: Reg,
        ra: Reg,
    },

    /// An Advanced SIMD or floating-point instruction (data processing, or a structure load or store), not yet decoded
    /// further: the word.
    Simd(u32),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum CmpRhs {
    Reg(Reg),
    Imm(u8),
}

/// What an instruction does to control flow: what discovery walks.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Flow {
    /// Goes on to the next instruction.
    Next,
    /// B: always to `offset`.
    Jump { offset: i64 },
    /// B.cond, CBZ, TBZ ...: to `offset` or the next instruction.
    CondJump { offset: i64 },
    /// BL: a call to `offset`, then the next instruction.
    Call { offset: i64 },
    /// BLR (and BLRAA ...): a call through a register.
    CallReg,
    /// BR (and BRAA ...): a jump through a register (a jump table, or a tail call).
    JumpReg,
    /// RET (and RETAA ...), ERET.
    Return,
    /// SVC: a supervisor call, then the next instruction.
    Svc,
    /// BRK, HLT, UDF, HVC, SMC, DCPS: the instruction traps.
    Trap,
}

impl Insn {
    pub fn flow(&self) -> Flow {
        match *self {
            Insn::B { link: false, offset } => Flow::Jump { offset },
            Insn::B { link: true, offset } => Flow::Call { offset },
            Insn::BCond { offset, .. } | Insn::Cbz { offset, .. } | Insn::Tbz { offset, .. } => {
                Flow::CondJump { offset }
            }
            Insn::BranchReg { op: BranchRegOp::Br, .. } => Flow::JumpReg,
            Insn::BranchReg { op: BranchRegOp::Blr, .. } => Flow::CallReg,
            Insn::BranchReg { op: BranchRegOp::Ret | BranchRegOp::Eret | BranchRegOp::Drps, .. } => Flow::Return,
            Insn::Svc { .. } => Flow::Svc,
            Insn::Brk { .. }
            | Insn::Hlt { .. }
            | Insn::Udf { .. }
            | Insn::Hvc { .. }
            | Insn::Smc { .. }
            | Insn::Dcps { .. } => Flow::Trap,
            _ => Flow::Next,
        }
    }
}
