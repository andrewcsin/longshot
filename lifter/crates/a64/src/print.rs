//! An instruction as text, the way LLVM's AArch64 disassembler writes it with `-M no-aliases` (which still applies the
//! aliases its printer writes by hand: the bitfield moves, MOVZ/MOVN as MOV, the SYS aliases). Its one use is checking
//! the decoder against llvm-mc; the lifter never reads it.

use crate::*;
use std::fmt::Write;

fn gpr(r: Reg, x64: bool, sp: bool) -> String {
    match (r.0, x64, sp) {
        (31, true, true) => "sp".into(),
        (31, false, true) => "wsp".into(),
        (31, true, false) => "xzr".into(),
        (31, false, false) => "wzr".into(),
        (n, true, _) => format!("x{n}"),
        (n, false, _) => format!("w{n}"),
    }
}
fn x(r: Reg) -> String {
    gpr(r, true, false)
}
fn w(r: Reg) -> String {
    gpr(r, false, false)
}
fn xsp(r: Reg) -> String {
    gpr(r, true, true)
}
fn r(sf: bool, r: Reg) -> String {
    gpr(r, sf, false)
}
fn rsp(sf: bool, r: Reg) -> String {
    gpr(r, sf, true)
}
fn fpr(size: Size, r: Reg) -> String {
    format!("{}{}", ["b", "h", "s", "d", "q"][size.0 as usize], r.0)
}

pub fn cond_name(c: Cond) -> &'static str {
    ["eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"][c.0 as usize & 15]
}

fn shift_name(s: Shift) -> &'static str {
    match s {
        Shift::Lsl => "lsl",
        Shift::Lsr => "lsr",
        Shift::Asr => "asr",
        Shift::Ror => "ror",
    }
}

fn extend_name(e: Extend) -> &'static str {
    match e {
        Extend::Uxtb => "uxtb",
        Extend::Uxth => "uxth",
        Extend::Uxtw => "uxtw",
        Extend::Uxtx => "uxtx",
        Extend::Sxtb => "sxtb",
        Extend::Sxth => "sxth",
        Extend::Sxtw => "sxtw",
        Extend::Sxtx => "sxtx",
    }
}

fn shifted(shift: Shift, amount: u8) -> String {
    if shift == Shift::Lsl && amount == 0 { String::new() } else { format!(", {} #{amount}", shift_name(shift)) }
}

fn barrier_option(crm: u8) -> String {
    match crm {
        15 => "sy".into(),
        14 => "st".into(),
        13 => "ld".into(),
        11 => "ish".into(),
        10 => "ishst".into(),
        9 => "ishld".into(),
        7 => "nsh".into(),
        6 => "nshst".into(),
        5 => "nshld".into(),
        3 => "osh".into(),
        2 => "oshst".into(),
        1 => "oshld".into(),
        n => format!("#{n}"),
    }
}

/// The names of the system registers the game is known to use. Others print in the generic form, which llvm-mc may
/// name: the check compares the generic form only with what it can.
/// `write`: for MSR, where a read-only register has no name.
pub fn sysreg_name(reg: SysReg, write: bool) -> String {
    let named = [
        // (register, name, read-only)
        (SysReg::NZCV, "NZCV", false),
        (SysReg::FPCR, "FPCR", false),
        (SysReg::FPSR, "FPSR", false),
        (SysReg::TPIDR_EL0, "TPIDR_EL0", false),
        (SysReg::TPIDRRO_EL0, "TPIDRRO_EL0", false),
        (SysReg::CNTVCT_EL0, "CNTVCT_EL0", true),
        (SysReg::CNTFRQ_EL0, "CNTFRQ_EL0", false),
        (SysReg::new(3, 3, 0, 0, 1), "CTR_EL0", true),
        (SysReg::new(3, 3, 0, 0, 7), "DCZID_EL0", true),
        (SysReg::new(3, 0, 0, 0, 0), "MIDR_EL1", true),
        (SysReg::new(3, 3, 4, 2, 6), "SSBS", false),
    ];
    for (r, n, read_only) in named {
        if r == reg && !(write && read_only) {
            return n.into();
        }
    }
    generic_sysreg(reg)
}

pub fn generic_sysreg(reg: SysReg) -> String {
    let (op0, op1, crn, crm, op2) = reg.fields();
    format!("S{op0}_{op1}_C{crn}_C{crm}_{op2}")
}

fn prefetch_op(op: u8) -> String {
    let kind = op >> 3;
    let target = (op >> 1) & 3;
    if op == 24 {
        return "ir".into(); // (PRFM IR, v8.9; a no-op prefetch on the A78C)
    }
    if kind == 3 {
        return format!("#{op}");
    }
    format!(
        "{}{}{}",
        ["pld", "pli", "pst"][kind as usize],
        ["l1", "l2", "l3", "slc"][target as usize],
        if op & 1 == 0 { "keep" } else { "strm" }
    )
}

/// An immediate in hex the way LLVM writes it: 0 as `0`.
fn hex(v: u16) -> String {
    if v == 0 { "0".into() } else { format!("{v:#x}") }
}

fn size_suffix(size: Size) -> &'static str {
    match size.0 {
        0 => "b",
        1 => "h",
        _ => "",
    }
}

fn acq_rel(acquire: bool, release: bool) -> &'static str {
    match (acquire, release) {
        (false, false) => "",
        (true, false) => "a",
        (false, true) => "l",
        (true, true) => "al",
    }
}

fn addr_text(addr: Addr, size: Size) -> String {
    match addr {
        Addr::Offset { rn, imm } => format!("[{}, #{imm}]", xsp(rn)),
        Addr::PreIndex { rn, imm } => format!("[{}, #{imm}]!", xsp(rn)),
        Addr::PostIndex { rn, imm } => format!("[{}], #{imm}", xsp(rn)),
        Addr::RegOffset { rn, rm, extend, shifted } => {
            // (LLVM's printMemExtend: LSL always shows the access size's shift, the S bit or not)
            let index = if extend.is_64() { x(rm) } else { w(rm) };
            if extend == Extend::Uxtx {
                format!("[{}, {index}, lsl #{}]", xsp(rn), size.0)
            } else if shifted {
                format!("[{}, {index}, {} #{}]", xsp(rn), extend_name(extend), size.0)
            } else {
                format!("[{}, {index}, {}]", xsp(rn), extend_name(extend))
            }
        }
        Addr::Literal { imm } => format!("#{imm}"),
    }
}

/// `insn` as llvm-mc's no-alias disassembly (mnemonic, a space, the operands).
pub fn print(insn: &Insn) -> String {
    let mut s = String::new();
    let o = &mut s;
    match *insn {
        Insn::Adr { page, rd, imm } => {
            let _ = write!(o, "{} {}, #{imm}", if page { "adrp" } else { "adr" }, x(rd));
        }
        Insn::AddSubImm { sf, sub, setflags, rd, rn, imm12, shift12 } => {
            let m = format!("{}{}", if sub { "sub" } else { "add" }, if setflags { "s" } else { "" });
            let d = if setflags { r(sf, rd) } else { rsp(sf, rd) };
            let _ = write!(o, "{m} {d}, {}, #{imm12}", rsp(sf, rn));
            if shift12 {
                o.push_str(", lsl #12");
            }
        }
        Insn::LogicalImm { sf, op, rd, rn, imm } => {
            let m = match op {
                LogicOp::And => "and",
                LogicOp::Orr => "orr",
                LogicOp::Eor => "eor",
                _ => "ands",
            };
            let d = if op == LogicOp::Ands { r(sf, rd) } else { rsp(sf, rd) };
            let width = if sf { 64 } else { 32 };
            if op == LogicOp::Orr && rn.is_31() && !any_movw(imm, width) {
                // (LLVM's printer: ORR from the zero register of a value MOVZ and MOVN can't make is MOV)
                let v = if sf { imm as i64 } else { imm as u32 as i32 as i64 };
                let _ = write!(o, "mov {d}, #{v}");
            } else {
                let _ = write!(o, "{m} {d}, {}, #{imm:#x}", r(sf, rn));
            }
        }
        Insn::MoveWide { sf, op, rd, imm16, hw } => {
            let shift = hw as u32 * 16;
            let width = if sf { 64 } else { 32 };
            let mask = if sf { u64::MAX } else { 0xffff_ffff };
            let signed = |v: u64| if sf { v as i64 } else { v as u32 as i32 as i64 };
            let value = (imm16 as u64) << shift;
            match op {
                MoveOp::Movz if !(value == 0 && shift != 0) => {
                    let _ = write!(o, "mov {}, #{}", r(sf, rd), signed(value));
                }
                MoveOp::Movn if movn_is_mov(!value & mask, shift, width) => {
                    let _ = write!(o, "mov {}, #{}", r(sf, rd), signed(!value & mask));
                }
                _ => {
                    let m = match op {
                        MoveOp::Movn => "movn",
                        MoveOp::Movz => "movz",
                        MoveOp::Movk => "movk",
                    };
                    let _ = write!(o, "{m} {}, #{imm16}", r(sf, rd));
                    if shift != 0 {
                        let _ = write!(o, ", lsl #{shift}");
                    }
                }
            }
        }
        Insn::Bitfield { sf, op, rd, rn, immr, imms } => bitfield(o, sf, op, rd, rn, immr, imms),
        Insn::Extr { sf, rd, rn, rm, lsb } => {
            let _ = write!(o, "extr {}, {}, {}, #{lsb}", r(sf, rd), r(sf, rn), r(sf, rm));
        }
        Insn::B { link, offset } => {
            let _ = write!(o, "{} #{offset}", if link { "bl" } else { "b" });
        }
        Insn::BCond { cond, offset } => {
            let _ = write!(o, "b.{} #{offset}", cond_name(cond));
        }
        Insn::Cbz { sf, nonzero, rt, offset } => {
            let _ = write!(o, "{} {}, #{offset}", if nonzero { "cbnz" } else { "cbz" }, r(sf, rt));
        }
        Insn::Tbz { nonzero, rt, bit, offset } => {
            let _ = write!(o, "{} {}, #{bit}, #{offset}", if nonzero { "tbnz" } else { "tbz" }, r(bit >= 32, rt));
        }
        Insn::BranchReg { op, rn, auth } => branch_reg(o, op, rn, auth),
        Insn::Svc { imm } => {
            let _ = write!(o, "svc #{}", hex(imm));
        }
        Insn::Hvc { imm } => {
            let _ = write!(o, "hvc #{}", hex(imm));
        }
        Insn::Smc { imm } => {
            let _ = write!(o, "smc #{}", hex(imm));
        }
        Insn::Brk { imm } => {
            let _ = write!(o, "brk #{}", hex(imm));
        }
        Insn::Hlt { imm } => {
            let _ = write!(o, "hlt #{}", hex(imm));
        }
        Insn::Dcps { level, imm } => {
            let _ = write!(o, "dcps{level}");
            if imm != 0 {
                let _ = write!(o, " #{}", hex(imm));
            }
        }
        Insn::Udf { imm } => {
            let _ = write!(o, "udf #{imm}");
        }
        Insn::Hint { imm } => {
            let _ = write!(o, "hint #{imm}");
        }
        Insn::Clrex { crm } => {
            let _ = write!(o, "clrex #{crm}");
        }
        Insn::Barrier { op, crm } => match op {
            Barrier::Dsb => {
                let _ = write!(o, "dsb {}", barrier_option(crm));
            }
            Barrier::Dmb => {
                let _ = write!(o, "dmb {}", barrier_option(crm));
            }
            Barrier::Isb => {
                if crm == 15 {
                    o.push_str("isb sy");
                } else {
                    let _ = write!(o, "isb #{crm}");
                }
            }
        },
        Insn::Pstate { op1, op2, crm } => {
            let name = match (op1, op2) {
                (0, 0) => {
                    o.push_str("cfinv");
                    return s;
                }
                (0, 3) => "UAO",
                (0, 4) => "PAN",
                (0, 5) => "SPSel",
                (3, 1) => "SSBS",
                (3, 6) => "DAIFSet",
                _ => "DAIFClr",
            };
            let _ = write!(o, "msr {name}, #{crm}");
        }
        Insn::Sys { l, op1, crn, crm, op2, rt } => {
            if l {
                let _ = write!(o, "sysl {}, #{op1}, c{crn}, c{crm}, #{op2}", x(rt));
            } else {
                let _ = write!(o, "sys #{op1}, c{crn}, c{crm}, #{op2}, {}", x(rt));
            }
        }
        Insn::Mrs { reg, rt } => {
            let _ = write!(o, "mrs {}, {}", x(rt), sysreg_name(reg, false));
        }
        Insn::Msr { reg, rt } => {
            let _ = write!(o, "msr {}, {}", sysreg_name(reg, true), x(rt));
        }
        Insn::LoadStore { kind, flavour, size, rt, addr } => load_store(o, kind, flavour, size, rt, addr),
        Insn::Pair { kind, nontemporal, size, rt, rt2, addr } => {
            let (m, reg_of): (&str, Box<dyn Fn(Reg) -> String>) = match kind {
                PairKind::Store => ("st", Box::new(move |q| r(size.0 == 3, q))),
                PairKind::Load => ("ld", Box::new(move |q| r(size.0 == 3, q))),
                PairKind::LoadSignedWord => ("ld", Box::new(x)),
                PairKind::StoreFp => ("st", Box::new(move |q| fpr(size, q))),
                PairKind::LoadFp => ("ld", Box::new(move |q| fpr(size, q))),
            };
            let m = format!(
                "{m}{}p{}",
                if nontemporal { "n" } else { "" },
                if kind == PairKind::LoadSignedWord { "sw" } else { "" }
            );
            let _ = write!(o, "{m} {}, {}, {}", reg_of(rt), reg_of(rt2), addr_text(addr, size));
        }
        Insn::Exclusive { load, ordered, size, rs, rt, rt2, rn } => {
            let pair = rt2.is_some();
            let x64 = size.0 == 3;
            let m = format!(
                "{}{}x{}{}",
                if load { "ld" } else { "st" },
                if ordered { if load { "a" } else { "l" } } else { "" },
                if pair { "p" } else { "r" },
                if pair { "" } else { size_suffix(size) }
            );
            let _ = write!(o, "{m} ");
            if !load {
                let _ = write!(o, "{}, ", w(rs));
            }
            let _ = write!(o, "{}, ", r(x64, rt));
            if let Some(rt2) = rt2 {
                let _ = write!(o, "{}, ", r(x64, rt2));
            }
            let _ = write!(o, "[{}]", xsp(rn));
        }
        Insn::Ordered { load, limited, size, rt, rn } => {
            let m = match (load, limited) {
                (true, false) => "ldar",
                (true, true) => "ldlar",
                (false, false) => "stlr",
                (false, true) => "stllr",
            };
            let _ = write!(o, "{m}{} {}, [{}]", size_suffix(size), r(size.0 == 3, rt), xsp(rn));
        }
        Insn::Ldapr { size, rt, rn } => {
            let _ = write!(o, "ldapr{} {}, [{}]", size_suffix(size), r(size.0 == 3, rt), xsp(rn));
        }
        Insn::Cas { pair, size, acquire, release, rs, rt, rn } => {
            let x64 = size.0 == 3;
            if pair {
                let next = |q: Reg| Reg(q.0 + 1);
                let _ = write!(
                    o,
                    "casp{} {}, {}, {}, {}, [{}]",
                    acq_rel(acquire, release),
                    r(x64, rs),
                    r(x64, next(rs)),
                    r(x64, rt),
                    r(x64, next(rt)),
                    xsp(rn)
                );
            } else {
                let _ = write!(
                    o,
                    "cas{}{} {}, {}, [{}]",
                    acq_rel(acquire, release),
                    size_suffix(size),
                    r(x64, rs),
                    r(x64, rt),
                    xsp(rn)
                );
            }
        }
        Insn::Atomic { op, size, acquire, release, rs, rt, rn } => {
            let name = match op {
                AtomicOp::Add => "ldadd",
                AtomicOp::Clr => "ldclr",
                AtomicOp::Eor => "ldeor",
                AtomicOp::Set => "ldset",
                AtomicOp::Smax => "ldsmax",
                AtomicOp::Smin => "ldsmin",
                AtomicOp::Umax => "ldumax",
                AtomicOp::Umin => "ldumin",
                AtomicOp::Swp => "swp",
            };
            let x64 = size.0 == 3;
            let _ = write!(
                o,
                "{name}{}{} {}, {}, [{}]",
                acq_rel(acquire, release),
                size_suffix(size),
                r(x64, rs),
                r(x64, rt),
                xsp(rn)
            );
        }
        Insn::LdrPac { b, writeback, rt, rn, imm } => {
            let _ = write!(o, "{} {}, [{}, #{imm}]", if b { "ldrab" } else { "ldraa" }, x(rt), xsp(rn));
            if writeback {
                o.push('!');
            }
        }
        Insn::LogicalReg { sf, op, rd, rn, rm, shift, amount } => {
            let m = match op {
                LogicOp::And => "and",
                LogicOp::Bic => "bic",
                LogicOp::Orr => "orr",
                LogicOp::Orn => "orn",
                LogicOp::Eor => "eor",
                LogicOp::Eon => "eon",
                LogicOp::Ands => "ands",
                LogicOp::Bics => "bics",
            };
            let _ = write!(o, "{m} {}, {}, {}{}", r(sf, rd), r(sf, rn), r(sf, rm), shifted(shift, amount));
        }
        Insn::AddSubReg { sf, sub, setflags, rd, rn, rm, shift, amount } => {
            let m = format!("{}{}", if sub { "sub" } else { "add" }, if setflags { "s" } else { "" });
            let _ = write!(o, "{m} {}, {}, {}{}", r(sf, rd), r(sf, rn), r(sf, rm), shifted(shift, amount));
        }
        Insn::AddSubExt { sf, sub, setflags, rd, rn, rm, extend, amount } => {
            let m = format!("{}{}", if sub { "sub" } else { "add" }, if setflags { "s" } else { "" });
            let d = if setflags { r(sf, rd) } else { rsp(sf, rd) };
            let index = if sf && extend.is_64() { x(rm) } else { w(rm) };
            let _ = write!(o, "{m} {d}, {}, {index}", rsp(sf, rn));
            let dest_sp = !setflags && rd.is_31();
            let uses_sp = dest_sp || rn.is_31();
            let lsl_form = uses_sp && ((sf && extend == Extend::Uxtx) || (!sf && extend == Extend::Uxtw));
            if lsl_form {
                if amount != 0 {
                    let _ = write!(o, ", lsl #{amount}");
                }
            } else {
                let _ = write!(o, ", {}", extend_name(extend));
                if amount != 0 {
                    let _ = write!(o, " #{amount}");
                }
            }
        }
        Insn::AddSubCarry { sf, sub, setflags, rd, rn, rm } => {
            let m = format!("{}{}", if sub { "sbc" } else { "adc" }, if setflags { "s" } else { "" });
            let _ = write!(o, "{m} {}, {}, {}", r(sf, rd), r(sf, rn), r(sf, rm));
        }
        Insn::Rmif { rn, shift, mask } => {
            let _ = write!(o, "rmif {}, #{shift}, #{mask}", x(rn));
        }
        Insn::Setf { sixteen, rn } => {
            let _ = write!(o, "setf{} {}", if sixteen { 16 } else { 8 }, w(rn));
        }
        Insn::CondCompare { sf, negate, rn, rhs, nzcv, cond } => {
            let rhs = match rhs {
                CmpRhs::Reg(q) => r(sf, q),
                CmpRhs::Imm(i) => format!("#{i}"),
            };
            let _ = write!(
                o,
                "{} {}, {rhs}, #{nzcv}, {}",
                if negate { "ccmn" } else { "ccmp" },
                r(sf, rn),
                cond_name(cond)
            );
        }
        Insn::CondSelect { sf, op, rd, rn, rm, cond } => {
            let m = match op {
                CselOp::Csel => "csel",
                CselOp::Csinc => "csinc",
                CselOp::Csinv => "csinv",
                CselOp::Csneg => "csneg",
            };
            let _ = write!(o, "{m} {}, {}, {}, {}", r(sf, rd), r(sf, rn), r(sf, rm), cond_name(cond));
        }
        Insn::DataProc1 { sf, op, rd, rn } => {
            let m = match op {
                DataProc1Op::Rbit => "rbit",
                DataProc1Op::Rev16 => "rev16",
                DataProc1Op::Rev32 => "rev32",
                DataProc1Op::Rev => "rev",
                DataProc1Op::Clz => "clz",
                DataProc1Op::Cls => "cls",
            };
            let _ = write!(o, "{m} {}, {}", r(sf, rd), r(sf, rn));
        }
        Insn::DataProc2 { sf, op, rd, rn, rm } => {
            let m = match op {
                DataProc2Op::Udiv => "udiv",
                DataProc2Op::Sdiv => "sdiv",
                DataProc2Op::Lslv => "lsl",
                DataProc2Op::Lsrv => "lsr",
                DataProc2Op::Asrv => "asr",
                DataProc2Op::Rorv => "ror",
                DataProc2Op::Pacga => {
                    let _ = write!(o, "pacga {}, {}, {}", x(rd), x(rn), xsp(rm));
                    return s;
                }
            };
            let _ = write!(o, "{m} {}, {}, {}", r(sf, rd), r(sf, rn), r(sf, rm));
        }
        Insn::Crc32 { castagnoli, size, rd, rn, rm } => {
            let _ = write!(
                o,
                "crc32{}{} {}, {}, {}",
                if castagnoli { "c" } else { "" },
                ["b", "h", "w", "x"][size.0 as usize],
                w(rd),
                w(rn),
                r(size.0 == 3, rm)
            );
        }
        Insn::Pac { op, rd, rn } => {
            let key = match op.key {
                PacKey::Ia => "ia",
                PacKey::Ib => "ib",
                PacKey::Da => "da",
                PacKey::Db => "db",
            };
            let m = if op.auth { "aut" } else { "pac" };
            match rn {
                Some(rn) => {
                    let _ = write!(o, "{m}{key} {}, {}", x(rd), xsp(rn));
                }
                None => {
                    // (PACIZA is "pac" + "i" + "z" + "a")
                    let _ = write!(o, "{m}{}z{} {}", &key[..1], &key[1..], x(rd));
                }
            }
        }
        Insn::Xpac { data, rd } => {
            let _ = write!(o, "{} {}", if data { "xpacd" } else { "xpaci" }, x(rd));
        }
        Insn::DataProc3 { sf, op, rd, rn, rm, ra } => {
            let (m, long) = match op {
                DataProc3Op::Madd => ("madd", false),
                DataProc3Op::Msub => ("msub", false),
                DataProc3Op::Smaddl => ("smaddl", true),
                DataProc3Op::Smsubl => ("smsubl", true),
                DataProc3Op::Umaddl => ("umaddl", true),
                DataProc3Op::Umsubl => ("umsubl", true),
                DataProc3Op::Smulh | DataProc3Op::Umulh => {
                    let m = if op == DataProc3Op::Smulh { "smulh" } else { "umulh" };
                    let _ = write!(o, "{m} {}, {}, {}", x(rd), x(rn), x(rm));
                    return s;
                }
            };
            if long {
                let _ = write!(o, "{m} {}, {}, {}, {}", x(rd), w(rn), w(rm), x(ra));
            } else {
                let _ = write!(o, "{m} {}, {}, {}, {}", r(sf, rd), r(sf, rn), r(sf, rm), r(sf, ra));
            }
        }
        Insn::Simd(word) => {
            let _ = write!(o, "<simd {word:#010x}>");
        }
    }
    s
}

/// LLVM's isAnyMOVZMovAlias: one MOVZ makes `value`.
fn any_movz(value: u64, width: u32) -> bool {
    let mut sh = 0;
    while sh <= width - 16 {
        if value & !(0xffffu64 << sh) == 0 {
            return true;
        }
        sh += 16;
    }
    false
}

/// LLVM's isAnyMOVWMovAlias: one MOVZ or one MOVN makes `value`.
fn any_movw(value: u64, width: u32) -> bool {
    let inverted = if width == 32 { !value & 0xffff_ffff } else { !value };
    any_movz(value, width) || any_movz(inverted, width)
}

/// LLVM's isMOVNMovAlias: MOVN prints as MOV unless MOVZ could make the value.
fn movn_is_mov(value: u64, shift: u32, width: u32) -> bool {
    if any_movz(value, width) {
        return false;
    }
    let mut inverted = !value;
    if width == 32 {
        inverted &= 0xffff_ffff;
    }
    if inverted == 0 && shift != 0 {
        return false;
    }
    inverted & !(0xffffu64 << shift) == 0
}

fn bitfield(o: &mut String, sf: bool, op: BitfieldOp, rd: Reg, rn: Reg, immr: u8, imms: u8) {
    let width: u8 = if sf { 64 } else { 32 };
    let (d, n) = (r(sf, rd), r(sf, rn));
    if op == BitfieldOp::Bfm {
        if rn.is_31() && (immr == 0 || imms < immr) {
            // (BFC takes its whole range, which reaches further than BFI's)
            let _ = write!(o, "bfc {d}, #{}, #{}", (width - immr) % width, imms + 1);
        } else if imms < immr {
            let _ = write!(o, "bfi {d}, {n}, #{}, #{}", (width - immr) % width, imms + 1);
        } else {
            let _ = write!(o, "bfxil {d}, {n}, #{immr}, #{}", imms - immr + 1);
        }
        return;
    }
    let signed = op == BitfieldOp::Sbfm;
    if immr == 0 {
        let name = match (imms, signed, sf) {
            (7, true, _) => Some("sxtb"),
            (15, true, _) => Some("sxth"),
            (31, true, true) => Some("sxtw"),
            (7, false, false) => Some("uxtb"),
            (15, false, false) => Some("uxth"),
            _ => None,
        };
        if let Some(name) = name {
            let _ = write!(o, "{name} {d}, {}", w(rn));
            return;
        }
    }
    if imms == width - 1 {
        let _ = write!(o, "{} {d}, {n}, #{immr}", if signed { "asr" } else { "lsr" });
        return;
    }
    if !signed && imms + 1 == immr {
        let _ = write!(o, "lsl {d}, {n}, #{}", width - 1 - imms);
        return;
    }
    if imms < immr {
        let _ = write!(o, "{} {d}, {n}, #{}, #{}", if signed { "sbfiz" } else { "ubfiz" }, width - immr, imms + 1);
    } else {
        let _ = write!(o, "{} {d}, {n}, #{immr}, #{}", if signed { "sbfx" } else { "ubfx" }, imms - immr + 1);
    }
}

fn branch_reg(o: &mut String, op: BranchRegOp, rn: Reg, auth: BranchAuth) {
    let base = match op {
        BranchRegOp::Br => "br",
        BranchRegOp::Blr => "blr",
        BranchRegOp::Ret => "ret",
        BranchRegOp::Eret => "eret",
        BranchRegOp::Drps => "drps",
    };
    let key = |b: bool| if b { "b" } else { "a" };
    match (op, auth) {
        (BranchRegOp::Eret | BranchRegOp::Drps, BranchAuth::None) => o.push_str(base),
        (_, BranchAuth::None) => {
            let _ = write!(o, "{base} {}", x(rn));
        }
        (_, BranchAuth::Sp { b }) => {
            let _ = write!(o, "{base}a{}", key(b));
        }
        (_, BranchAuth::Zero { b }) => {
            let _ = write!(o, "{base}a{}z {}", key(b), x(rn));
        }
        (_, BranchAuth::Reg { b, rm }) => {
            let _ = write!(o, "{base}a{} {}, {}", key(b), x(rn), xsp(rm));
        }
    }
}

fn load_store(o: &mut String, kind: LsKind, flavour: LsFlavour, size: Size, rt: Reg, addr: Addr) {
    let base = match (kind, flavour) {
        (LsKind::Prefetch, LsFlavour::Unscaled) => "prfum",
        (LsKind::Prefetch, _) => "prfm",
        (LsKind::Store | LsKind::StoreFp, LsFlavour::Normal) => "str",
        (LsKind::Store | LsKind::StoreFp, LsFlavour::Unscaled) => "stur",
        (LsKind::Store | LsKind::StoreFp, LsFlavour::Unprivileged) => "sttr",
        (_, LsFlavour::Normal) => "ldr",
        (_, LsFlavour::Unscaled) => "ldur",
        (_, LsFlavour::Unprivileged) => "ldtr",
    };
    let (suffix, reg) = match kind {
        LsKind::Store | LsKind::Load => (size_suffix(size), r(size.0 == 3, rt)),
        LsKind::LoadSigned { x64 } => (["sb", "sh", "sw"][size.0 as usize], r(x64, rt)),
        LsKind::StoreFp | LsKind::LoadFp => ("", fpr(size, rt)),
        LsKind::Prefetch => ("", prefetch_op(rt.0)),
    };
    let _ = write!(o, "{base}{suffix} {reg}, {}", addr_text(addr, size));
}
