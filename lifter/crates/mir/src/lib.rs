//! The lifter's mid IR: one guest function as blocks of typed SSA values.
//!
//! **The model.** Guest state (registers, flags, the system registers the game reads) lives in [`Loc`]ations, read with
//! [`Op::Get`] and written with [`Op::Set`]. Every value is defined once by one instruction, and is used only in the
//! block that defines it: what flows between blocks, and between guest instructions, is guest state. A writer gives each
//! location a local slot that the compiler keeps in a host register (LLVM's mem2reg) and moves it to and from the
//! context only where something outside the function can see it: calls, supervisor calls, hook sites, exits. So the IR
//! needs no phis, and a pass that edits it (a hook site, a fast path) cannot break SSA.
//!
//! **Memory.** Guest memory is one flat window ([`Op::Load`], [`Op::Store`]): an address is a 64-bit value. A store the
//! GPU may read marks its pages ([`Op::Mark`], explicit, so that a pass may merge them); a store through SP marks none.
//!
//! **Control.** A block ends in a [`Term`]: a jump or branch to a block of this function, a tail call of another
//! function, a return, an indirect jump, a switch over a recovered jump table, or a trap. An [`Edge`] that goes back
//! (to an address at or below the branch's) polls for an interrupt first, as the old lifter's back edges do.

use std::fmt::{self, Display, Formatter};

mod verify;
pub use verify::VerifyError;

/// A value's type.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Type {
    /// A condition or a flag.
    I1,
    /// A byte.
    I8,
    /// A halfword.
    I16,
    /// A word (a W register's value).
    I32,
    /// A doubleword (an X register's value, an address).
    I64,
    /// A quadword (a pair, a 64 × 64 product).
    I128,
}

impl Type {
    /// Its width in bits.
    pub fn bits(self) -> u32 {
        match self {
            Type::I1 => 1,
            Type::I8 => 8,
            Type::I16 => 16,
            Type::I32 => 32,
            Type::I64 => 64,
            Type::I128 => 128,
        }
    }

    /// The integer type of `bits` bits (1, 8, 16, 32, 64, 128).
    pub fn int(bits: u32) -> Option<Type> {
        Some(match bits {
            1 => Type::I1,
            8 => Type::I8,
            16 => Type::I16,
            32 => Type::I32,
            64 => Type::I64,
            128 => Type::I128,
            _ => return None,
        })
    }

    /// The type of a `bytes`-byte memory access.
    pub fn of_bytes(bytes: u32) -> Option<Type> {
        Type::int(bytes * 8)
    }

    /// The mask of its bits.
    pub fn mask(self) -> u128 {
        if self == Type::I128 { u128::MAX } else { (1u128 << self.bits()) - 1 }
    }
}

impl Display for Type {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        write!(f, "i{}", self.bits())
    }
}

/// A condition flag.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Flag {
    /// Negative.
    N,
    /// Zero.
    Z,
    /// Carry.
    C,
    /// Overflow.
    V,
}

/// A piece of guest state.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Loc {
    /// X0 to X30 (an `i64`).
    X(u8),
    /// The stack pointer (an `i64`).
    Sp,
    /// A condition flag (an `i1`).
    Flag(Flag),
    /// TPIDR_EL0, the thread pointer (an `i64`).
    Tpidr,
    /// TPIDRRO_EL0, the OS's thread pointer (an `i64`).
    TpidrRo,
    /// FPCR (an `i64`: its upper half holds the host's inhibit bit).
    Fpcr,
    /// FPSR (an `i64`).
    Fpsr,
}

impl Loc {
    /// The type of its value.
    pub fn ty(self) -> Type {
        match self {
            Loc::Flag(_) => Type::I1,
            _ => Type::I64,
        }
    }

    /// Every location, in a fixed order (a writer's slots).
    pub fn all() -> impl Iterator<Item = Loc> {
        (0..31u8).map(Loc::X).chain([Loc::Sp]).chain([Flag::N, Flag::Z, Flag::C, Flag::V].map(Loc::Flag)).chain([
            Loc::Tpidr,
            Loc::TpidrRo,
            Loc::Fpcr,
            Loc::Fpsr,
        ])
    }
}

impl Display for Loc {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        match self {
            Loc::X(n) => write!(f, "x{n}"),
            Loc::Sp => f.write_str("sp"),
            Loc::Flag(flag) => write!(f, "{}", ["n", "z", "c", "v"][*flag as usize]),
            Loc::Tpidr => f.write_str("tpidr_el0"),
            Loc::TpidrRo => f.write_str("tpidrro_el0"),
            Loc::Fpcr => f.write_str("fpcr"),
            Loc::Fpsr => f.write_str("fpsr"),
        }
    }
}

/// A two-operand integer operation, as LLVM defines it: a division by zero or a shift by the width or more is not
/// defined, so the semantics guard them (the guest's division by zero is 0; its shifts take the amount modulo the width).
#[allow(missing_docs)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum BinOp {
    Add,
    Sub,
    Mul,
    UDiv,
    SDiv,
    And,
    Or,
    Xor,
    Shl,
    LShr,
    AShr,
}

/// A one-operand integer operation.
#[allow(missing_docs)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum UnOp {
    Not,
    Neg,
    /// Leading zeros (the width, for 0).
    Ctlz,
    BitReverse,
    ByteSwap,
}

/// A comparison's predicate (signed or unsigned, as its name says).
#[allow(missing_docs)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Pred {
    Eq,
    Ne,
    Ult,
    Ule,
    Ugt,
    Uge,
    Slt,
    Sle,
    Sgt,
    Sge,
}

/// A width change.
#[allow(missing_docs)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Cast {
    Zext,
    Sext,
    Trunc,
}

/// An atomic access's ordering.
#[allow(missing_docs)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Order {
    Acquire,
    Release,
    SeqCst,
}

/// An atomic read-modify-write's operation.
#[allow(missing_docs)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Rmw {
    Xchg,
    Add,
    And,
    Or,
    Xor,
    Max,
    Min,
    UMax,
    UMin,
}

/// Where a store goes, as far as the GPU's view of memory is concerned.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Space {
    /// Anywhere: the store marks its pages (an explicit [`Op::Mark`] follows it).
    Guest,
    /// Through SP: the guest stack, which the GPU never reads; no mark.
    Stack,
}

/// A value: the result of the instruction of that index.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Value(pub u32);

impl Display for Value {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        write!(f, "v{}", self.0)
    }
}

/// A block of the function.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct BlockId(pub u32);

impl Display for BlockId {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        write!(f, "b{}", self.0)
    }
}

/// An instruction.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Op {
    /// A constant (its low `ty.bits()` bits).
    Const {
        /// Its type.
        ty: Type,
        /// Its bits.
        value: u128,
    },
    /// The value of a location.
    Get(Loc),
    /// A location's new value (of the location's type).
    Set(Loc, Value),
    /// `a op b`, both of one type.
    Bin(BinOp, Value, Value),
    /// `op a`.
    Un(UnOp, Value),
    /// `a pred b`, an `i1`.
    Cmp(Pred, Value, Value),
    /// `cond ? a : b`.
    Select(Value, Value, Value),
    /// `a` widened or narrowed to a type.
    Cast(Cast, Type, Value),
    /// A load of `ty` from guest memory; atomic when `order` says.
    Load {
        /// What it reads.
        ty: Type,
        /// Its address (an `i64`).
        addr: Value,
        /// Its ordering, for an atomic load.
        order: Option<Order>,
    },
    /// A store to guest memory; atomic when `order` says.
    Store {
        /// Its address.
        addr: Value,
        /// What it writes.
        value: Value,
        /// Its space.
        space: Space,
        /// Its ordering, for an atomic store.
        order: Option<Order>,
    },
    /// The pages of `bytes` bytes from `addr` marked written (the first and the last byte's pages).
    Mark {
        /// The first byte.
        addr: Value,
        /// How many bytes.
        bytes: u32,
    },
    /// An atomic read-modify-write: the old value.
    AtomicRmw {
        /// The operation.
        op: Rmw,
        /// The address.
        addr: Value,
        /// The operand.
        value: Value,
        /// Its ordering.
        order: Order,
    },
    /// An atomic compare and swap, sequentially consistent: the old value.
    CmpXchg {
        /// The address.
        addr: Value,
        /// The value it must hold.
        expected: Value,
        /// The value it gets if it does.
        new: Value,
    },
    /// A full memory barrier.
    Fence,
    /// LDXR: an exclusive load of `bytes` (1 to 8) bytes, an `i64` (the runtime's monitor).
    Ldxr {
        /// The address.
        addr: Value,
        /// Its size.
        bytes: u32,
    },
    /// STXR: an exclusive store, its status (0 when it stored), an `i32`.
    Stxr {
        /// The address.
        addr: Value,
        /// Its size.
        bytes: u32,
        /// The value (an `i64`).
        value: Value,
    },
    /// LDXP: an exclusive load of two `bytes`-byte halves, an `i128` (the low half first).
    Ldxp {
        /// The address.
        addr: Value,
        /// Each half's size.
        bytes: u32,
    },
    /// STXP: an exclusive store of two halves, its status, an `i32`.
    Stxp {
        /// The address.
        addr: Value,
        /// Each half's size.
        bytes: u32,
        /// The low half (an `i64`).
        lo: Value,
        /// The high half (an `i64`).
        hi: Value,
    },
    /// CLREX.
    Clrex,
    /// The virtual counter (CNTVCT_EL0), an `i64`.
    Counter,
    /// A call of the guest function at `target` (whose X30 the semantics have set). The guest state is the callee's
    /// during it: a writer moves it to the context before and back after.
    Call {
        /// The callee's entry.
        target: u64,
    },
    /// A call through a register (BLR), `usual`: the target it is called directly for (A64_DEVIRT), if any.
    CallIndirect {
        /// The target address (an `i64`).
        target: Value,
        /// A known usual target, called directly when it is the one.
        usual: Option<u64>,
    },
    /// SVC #imm: the host's supervisor call, with the guest state in the context.
    Svc {
        /// The call's number.
        imm: u16,
    },
}

/// Where an edge goes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Dest {
    /// A block of this function.
    Block(BlockId),
    /// Another function, by a tail call.
    Tail(u64),
    /// An address that is no entry and no instruction of this function: the guest stops there.
    BadTarget(u64),
}

/// An edge of the control-flow graph.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Edge {
    /// Where it goes.
    pub to: Dest,
    /// Whether it polls for an interrupt first (a loop's back edge).
    pub poll: bool,
}

impl Edge {
    /// An edge to `to`, polling or not.
    pub fn new(to: Dest, poll: bool) -> Edge {
        Edge { to, poll }
    }
}

/// How a block ends.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Term {
    /// Always to one place.
    Jump(Edge),
    /// To `then` if `cond` (an `i1`), else to `otherwise`.
    Branch {
        /// The condition.
        cond: Value,
        /// Where it goes when true.
        then: Edge,
        /// Where it goes when false.
        otherwise: Edge,
    },
    /// A recovered jump table: to the case whose address `value` is; any other value is an indirect jump to it.
    Switch {
        /// The target address (an `i64`).
        value: Value,
        /// Each address the table holds, and where it goes.
        cases: Vec<(u64, Edge)>,
    },
    /// RET: back to the caller.
    Return,
    /// BR that is no recovered table: an indirect tail call of what the address holds.
    IndirectJump(Value),
    /// The guest stops at `pc` (BRK, UDF, an instruction no semantics cover), `word` its instruction.
    Trap {
        /// The instruction's address.
        pc: u64,
        /// Its word.
        word: u32,
    },
}

impl Op {
    /// The values it reads, for a pass to rewrite.
    pub fn operands_mut(&mut self) -> Vec<&mut Value> {
        match self {
            Op::Const { .. } | Op::Get(_) | Op::Fence | Op::Clrex | Op::Counter | Op::Call { .. } | Op::Svc { .. } => {
                Vec::new()
            }
            Op::Set(_, v) | Op::Un(_, v) | Op::Cast(_, _, v) => vec![v],
            Op::Bin(_, a, b) | Op::Cmp(_, a, b) => vec![a, b],
            Op::Select(c, a, b) => vec![c, a, b],
            Op::Load { addr, .. } | Op::Mark { addr, .. } | Op::Ldxr { addr, .. } | Op::Ldxp { addr, .. } => vec![addr],
            Op::Store { addr, value, .. } | Op::AtomicRmw { addr, value, .. } | Op::Stxr { addr, value, .. } => {
                vec![addr, value]
            }
            Op::CmpXchg { addr, expected, new } => vec![addr, expected, new],
            Op::Stxp { addr, lo, hi, .. } => vec![addr, lo, hi],
            Op::CallIndirect { target, .. } => vec![target],
        }
    }

    /// The values it reads.
    pub fn operands(&self) -> Vec<Value> {
        self.clone().operands_mut().into_iter().map(|v| *v).collect()
    }

    /// Whether it does nothing but make its value (a pass may drop it when nothing reads it). A plain load is one: the
    /// guest reads memory it may read.
    pub fn is_pure(&self) -> bool {
        matches!(
            self,
            Op::Const { .. }
                | Op::Get(_)
                | Op::Bin(..)
                | Op::Un(..)
                | Op::Cmp(..)
                | Op::Select(..)
                | Op::Cast(..)
                | Op::Load { order: None, .. }
        )
    }

    /// Whether the guest state goes to the context and back across it (a call, an SVC): every location is read
    /// there, and may have changed after.
    pub fn exposes_state(&self) -> bool {
        matches!(self, Op::Call { .. } | Op::CallIndirect { .. } | Op::Svc { .. })
    }
}

impl Term {
    /// The value it reads, if any, for a pass to rewrite.
    pub fn operand_mut(&mut self) -> Option<&mut Value> {
        match self {
            Term::Branch { cond: v, .. } | Term::Switch { value: v, .. } | Term::IndirectJump(v) => Some(v),
            Term::Jump(_) | Term::Return | Term::Trap { .. } => None,
        }
    }

    /// Whether the guest state leaves the function by it (to the caller, another function, the host): every location
    /// is read there. A jump to one of the function's blocks keeps it.
    pub fn exposes_state(&self) -> bool {
        match self {
            Term::Return | Term::IndirectJump(_) | Term::Trap { .. } | Term::Switch { .. } => true,
            Term::Jump(_) | Term::Branch { .. } => self.edges().iter().any(|e| !matches!(e.to, Dest::Block(_))),
        }
    }

    /// The edges it leaves by.
    pub fn edges(&self) -> Vec<Edge> {
        match self {
            Term::Jump(e) => vec![*e],
            Term::Branch { then, otherwise, .. } => vec![*then, *otherwise],
            Term::Switch { cases, .. } => cases.iter().map(|(_, e)| *e).collect(),
            Term::Return | Term::IndirectJump(_) | Term::Trap { .. } => Vec::new(),
        }
    }
}

/// One instruction: what it does and its result's type (`None`: it has no result).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Inst {
    /// What it does.
    pub op: Op,
    /// Its result's type.
    pub ty: Option<Type>,
}

/// A block: the guest address it starts at, its instructions, and how it ends.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Block {
    /// The guest address of its first instruction.
    pub pc: u64,
    /// Its instructions, in order.
    pub insts: Vec<Value>,
    /// How it ends (`None` while it is being built).
    pub term: Option<Term>,
}

/// A guest function.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Function {
    /// Its entry address: its name is `f_<entry>`.
    pub entry: u64,
    /// The block control enters at.
    pub start: BlockId,
    insts: Vec<Inst>,
    blocks: Vec<Block>,
}

impl Function {
    /// An empty function of this entry, with its first block (at the entry).
    pub fn new(entry: u64) -> Function {
        let mut f = Function { entry, start: BlockId(0), insts: Vec::new(), blocks: Vec::new() };
        f.start = f.add_block(entry);
        f
    }

    /// Its name: `f_<entry>`, as the old lifter's.
    pub fn name(&self) -> String {
        format!("f_{:08x}", self.entry)
    }

    /// A new, empty block starting at `pc`.
    pub fn add_block(&mut self, pc: u64) -> BlockId {
        self.blocks.push(Block { pc, insts: Vec::new(), term: None });
        BlockId(self.blocks.len() as u32 - 1)
    }

    /// The block `b`.
    pub fn block(&self, b: BlockId) -> &Block {
        &self.blocks[b.0 as usize]
    }

    /// Every block, with its id, in creation order.
    pub fn blocks(&self) -> impl Iterator<Item = (BlockId, &Block)> {
        self.blocks.iter().enumerate().map(|(i, b)| (BlockId(i as u32), b))
    }

    /// How many blocks it has.
    pub fn block_count(&self) -> usize {
        self.blocks.len()
    }

    /// The instruction that defines `v`.
    pub fn inst(&self, v: Value) -> &Inst {
        &self.insts[v.0 as usize]
    }

    /// `v`'s type, if it is a value.
    pub fn ty(&self, v: Value) -> Option<Type> {
        self.insts.get(v.0 as usize).and_then(|i| i.ty)
    }

    /// Appends `op` to block `b`: its value. Its type is worked out from the op and its operands.
    pub fn push(&mut self, b: BlockId, op: Op) -> Value {
        let ty = self.result_type(&op);
        let v = Value(self.insts.len() as u32);
        self.insts.push(Inst { op, ty });
        self.blocks[b.0 as usize].insts.push(v);
        v
    }

    /// A new instruction in no block yet, its type worked out as [`Function::push`]'s: a pass places it with
    /// [`Function::set_insts`].
    pub fn detached(&mut self, op: Op) -> Value {
        let ty = self.result_type(&op);
        let v = Value(self.insts.len() as u32);
        self.insts.push(Inst { op, ty });
        v
    }

    /// Block `b`'s instructions replaced by `insts`, in that order (a pass's rewrite of it; [`Function::verify`]
    /// checks that each is defined before its uses).
    pub fn set_insts(&mut self, b: BlockId, insts: Vec<Value>) {
        self.blocks[b.0 as usize].insts = insts;
    }

    /// The op that defines `v`, for a pass to rewrite (its type stays: a rewrite keeps the value's type).
    pub fn op_mut(&mut self, v: Value) -> &mut Op {
        &mut self.insts[v.0 as usize].op
    }

    /// Block `b`'s terminator, for a pass to rewrite.
    pub fn term_mut(&mut self, b: BlockId) -> Option<&mut Term> {
        self.blocks[b.0 as usize].term.as_mut()
    }

    /// Ends block `b` with `term`.
    pub fn terminate(&mut self, b: BlockId, term: Term) {
        self.blocks[b.0 as usize].term = Some(term);
    }

    /// Whether block `b` has its terminator.
    pub fn is_terminated(&self, b: BlockId) -> bool {
        self.blocks[b.0 as usize].term.is_some()
    }

    /// The locations any instruction of the function sets.
    pub fn written(&self) -> std::collections::BTreeSet<Loc> {
        self.insts
            .iter()
            .filter_map(|i| match i.op {
                Op::Set(loc, _) => Some(loc),
                _ => None,
            })
            .collect()
    }

    fn result_type(&self, op: &Op) -> Option<Type> {
        let of = |v: &Value| self.ty(*v);
        match op {
            Op::Const { ty, .. } | Op::Load { ty, .. } | Op::Cast(_, ty, _) => Some(*ty),
            Op::Get(loc) => Some(loc.ty()),
            Op::Bin(_, a, _) | Op::Un(_, a) => of(a),
            Op::Select(_, a, _) => of(a),
            Op::AtomicRmw { value, .. } => of(value),
            Op::CmpXchg { expected, .. } => of(expected),
            Op::Cmp(..) => Some(Type::I1),
            Op::Ldxr { .. } | Op::Counter => Some(Type::I64),
            Op::Ldxp { .. } => Some(Type::I128),
            Op::Stxr { .. } | Op::Stxp { .. } => Some(Type::I32),
            Op::Set(..)
            | Op::Store { .. }
            | Op::Mark { .. }
            | Op::Fence
            | Op::Clrex
            | Op::Call { .. }
            | Op::CallIndirect { .. }
            | Op::Svc { .. } => None,
        }
    }

    /// Checks the IR's rules: every block ends; every operand is a value of this function, defined earlier in the same
    /// block, of the type its op needs; every edge goes to a block that exists.
    pub fn verify(&self) -> Result<(), VerifyError> {
        verify::verify(self)
    }
}

impl Display for Op {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        match self {
            Op::Const { ty, value } => write!(f, "const {ty} {value:#x}"),
            Op::Get(loc) => write!(f, "get {loc}"),
            Op::Set(loc, v) => write!(f, "set {loc}, {v}"),
            Op::Bin(op, a, b) => write!(f, "{} {a}, {b}", format!("{op:?}").to_lowercase()),
            Op::Un(op, a) => write!(f, "{} {a}", format!("{op:?}").to_lowercase()),
            Op::Cmp(p, a, b) => write!(f, "cmp {} {a}, {b}", format!("{p:?}").to_lowercase()),
            Op::Select(c, a, b) => write!(f, "select {c}, {a}, {b}"),
            Op::Cast(c, ty, a) => write!(f, "{} {a} to {ty}", format!("{c:?}").to_lowercase()),
            Op::Load { ty, addr, order } => write!(f, "load {ty} [{addr}]{}", order_text(*order)),
            Op::Store { addr, value, space, order } => {
                write!(
                    f,
                    "store [{addr}], {value}{}{}",
                    if *space == Space::Stack { " stack" } else { "" },
                    order_text(*order)
                )
            }
            Op::Mark { addr, bytes } => write!(f, "mark [{addr}], {bytes}"),
            Op::AtomicRmw { op, addr, value, order } => {
                write!(f, "atomic {} [{addr}], {value} {order:?}", format!("{op:?}").to_lowercase())
            }
            Op::CmpXchg { addr, expected, new } => write!(f, "cmpxchg [{addr}], {expected}, {new}"),
            Op::Fence => f.write_str("fence"),
            Op::Ldxr { addr, bytes } => write!(f, "ldxr [{addr}], {bytes}"),
            Op::Stxr { addr, bytes, value } => write!(f, "stxr [{addr}], {bytes}, {value}"),
            Op::Ldxp { addr, bytes } => write!(f, "ldxp [{addr}], {bytes}"),
            Op::Stxp { addr, bytes, lo, hi } => write!(f, "stxp [{addr}], {bytes}, {lo}, {hi}"),
            Op::Clrex => f.write_str("clrex"),
            Op::Counter => f.write_str("counter"),
            Op::Call { target } => write!(f, "call f_{target:08x}"),
            Op::CallIndirect { target, usual: None } => write!(f, "call [{target}]"),
            Op::CallIndirect { target, usual: Some(u) } => write!(f, "call [{target}] usually f_{u:08x}"),
            Op::Svc { imm } => write!(f, "svc {imm:#x}"),
        }
    }
}

fn order_text(order: Option<Order>) -> String {
    order.map_or_else(String::new, |o| format!(" {o:?}"))
}

impl Display for Edge {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        match self.to {
            Dest::Block(b) => write!(f, "{b}")?,
            Dest::Tail(t) => write!(f, "tail f_{t:08x}")?,
            Dest::BadTarget(t) => write!(f, "bad {t:#x}")?,
        }
        if self.poll { f.write_str(" (poll)") } else { Ok(()) }
    }
}

impl Display for Term {
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        match self {
            Term::Jump(e) => write!(f, "jump {e}"),
            Term::Branch { cond, then, otherwise } => write!(f, "branch {cond}, {then}, {otherwise}"),
            Term::Switch { value, cases } => {
                write!(f, "switch {value}")?;
                for (a, e) in cases {
                    write!(f, ", {a:#x}: {e}")?;
                }
                f.write_str(", else jump [value]")
            }
            Term::Return => f.write_str("return"),
            Term::IndirectJump(v) => write!(f, "jump [{v}]"),
            Term::Trap { pc, word } => write!(f, "trap {pc:#x} {word:08x}"),
        }
    }
}

impl Display for Function {
    /// A readable dump: each block, its instructions, its end.
    fn fmt(&self, f: &mut Formatter<'_>) -> fmt::Result {
        writeln!(f, "{} (start {}):", self.name(), self.start)?;
        for (id, b) in self.blocks() {
            writeln!(f, "{id} @{:x}:", b.pc)?;
            for &v in &b.insts {
                let inst = self.inst(v);
                match inst.ty {
                    Some(ty) => writeln!(f, "  {v}: {ty} = {}", inst.op)?,
                    None => writeln!(f, "  {}", inst.op)?,
                }
            }
            match &b.term {
                Some(t) => writeln!(f, "  {t}")?,
                None => writeln!(f, "  (no end)")?,
            }
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn builds_and_prints() {
        let mut f = Function::new(0x8000_1000);
        let b = f.start;
        let x1 = f.push(b, Op::Get(Loc::X(1)));
        let four = f.push(b, Op::Const { ty: Type::I64, value: 4 });
        let sum = f.push(b, Op::Bin(BinOp::Add, x1, four));
        f.push(b, Op::Set(Loc::X(0), sum));
        f.terminate(b, Term::Return);
        f.verify().unwrap();
        let text = f.to_string();
        assert!(text.contains("v2: i64 = add v0, v1"), "{text}");
        assert!(text.contains("set x0, v2"));
        assert_eq!(f.written().into_iter().collect::<Vec<_>>(), vec![Loc::X(0)]);
    }
}
