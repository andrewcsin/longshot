//! The IR's rules, checked (Function::verify).

use crate::*;
use std::collections::HashMap;

/// A broken rule: which block, and what.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("{function}: {block}: {what}")]
pub struct VerifyError {
    /// The function's name.
    pub function: String,
    /// The block.
    pub block: BlockId,
    /// What is wrong.
    pub what: String,
}

struct Checker<'f> {
    f: &'f Function,
    /// Each value's block and its place in it.
    at: HashMap<Value, (BlockId, usize)>,
}

impl Checker<'_> {
    fn operand(&self, b: BlockId, pos: usize, v: Value) -> Result<Type, String> {
        match self.at.get(&v) {
            Some(&(vb, vp)) if vb == b && vp < pos => self.f.ty(v).ok_or_else(|| format!("{v} has no value")),
            Some(&(vb, _)) if vb == b => Err(format!("{v} is used before it is defined")),
            Some(&(vb, _)) => Err(format!("{v} is defined in {vb}: a value is used only in its own block")),
            None => Err(format!("{v} is no instruction of this function")),
        }
    }

    fn of(&self, b: BlockId, pos: usize, v: Value, want: Type, role: &str) -> Result<(), String> {
        let ty = self.operand(b, pos, v)?;
        if ty == want { Ok(()) } else { Err(format!("{role} {v} is {ty}, not {want}")) }
    }

    fn same(&self, b: BlockId, pos: usize, x: Value, y: Value) -> Result<Type, String> {
        let (tx, ty) = (self.operand(b, pos, x)?, self.operand(b, pos, y)?);
        if tx == ty { Ok(tx) } else { Err(format!("{x} is {tx} and {y} is {ty}")) }
    }

    fn inst(&self, b: BlockId, pos: usize, v: Value) -> Result<(), String> {
        use Op::*;
        let i64 = Type::I64;
        match &self.f.inst(v).op {
            Const { ty, value } => {
                if ty.is_vector() || ty.is_float() {
                    return Err(format!("{v}: a constant of {ty} (constants are integers)"));
                }
                if value & !ty.mask() != 0 {
                    return Err(format!("{v}: {value:#x} does not fit {ty}"));
                }
            }
            Get(_) | Fence | Clrex | Counter | Call { .. } | Svc { .. } => {}
            Set(loc, x) => self.of(b, pos, *x, loc.ty(), &format!("the value set to {loc},"))?,
            Bin(_, x, y) | Cmp(_, x, y) => {
                let t = self.same(b, pos, *x, *y)?;
                int(t, v)?;
            }
            Un(_, x) => int(self.operand(b, pos, *x)?, v)?,
            Select(c, x, y) => {
                let t = self.same(b, pos, *x, *y)?;
                let ct = self.operand(b, pos, *c)?;
                if ct != Type::I1 && ct != t.with_elem(Type::I1) {
                    return Err(format!("{v}: the condition {c} is {ct}, for {t}"));
                }
            }
            Cast(cast, to, x) => {
                let from = self.operand(b, pos, *x)?;
                int(from, v)?;
                int(*to, v)?;
                let ok = from.lanes() == to.lanes()
                    && match cast {
                        crate::Cast::Zext | crate::Cast::Sext => to.elem().bits() > from.elem().bits(),
                        crate::Cast::Trunc => to.elem().bits() < from.elem().bits(),
                    };
                if !ok {
                    return Err(format!("{v}: {cast:?} of {from} to {to}"));
                }
            }
            Bitcast(to, x) => {
                let from = self.operand(b, pos, *x)?;
                if from.bits() != to.bits() || from.elem() == Type::I1 || to.elem() == Type::I1 {
                    return Err(format!("{v}: a bitcast of {from} to {to}"));
                }
            }
            FBin(_, x, y) | FCmp(_, x, y) => float(self.same(b, pos, *x, *y)?, v)?,
            FUn(_, x) => float(self.operand(b, pos, *x)?, v)?,
            Fma(x, y, z) => {
                let t = self.same(b, pos, *x, *y)?;
                self.of(b, pos, *z, t, "the addend")?;
                float(t, v)?;
            }
            FCast(cast, to, x) => {
                let from = self.operand(b, pos, *x)?;
                let (fb, tb) = (from.elem().bits(), to.elem().bits());
                let ok = from.lanes() == to.lanes()
                    && match cast {
                        crate::FCast::Ext => from.is_float() && to.is_float() && tb > fb,
                        crate::FCast::Trunc => from.is_float() && to.is_float() && tb < fb,
                        crate::FCast::FromSigned | crate::FCast::FromUnsigned => {
                            from.is_int() && from.elem() != Type::I1 && to.is_float()
                        }
                        crate::FCast::ToSigned | crate::FCast::ToUnsigned => {
                            from.is_float() && to.is_int() && to.elem() != Type::I1
                        }
                    };
                if !ok {
                    return Err(format!("{v}: {cast:?} of {from} to {to}"));
                }
            }
            Extract(x, lane) => lane_of(self.operand(b, pos, *x)?, *lane, v)?,
            ExtractAt(x, i) => {
                let t = self.operand(b, pos, *x)?;
                let it = self.operand(b, pos, *i)?;
                if !t.is_vector() || it.is_vector() || !it.is_int() || it == Type::I1 {
                    return Err(format!("{v}: element {it} of {t}"));
                }
            }
            Insert(x, lane, e) => {
                let t = self.operand(b, pos, *x)?;
                lane_of(t, *lane, v)?;
                self.of(b, pos, *e, t.elem(), "the element")?;
            }
            Shuffle(x, y, mask) => {
                let t = self.same(b, pos, *x, *y)?;
                if !t.is_vector() || mask.len() < 2 || mask.len() > 64 {
                    return Err(format!("{v}: a shuffle of {t} by {} lanes", mask.len()));
                }
                if let Some(bad) = mask.iter().find(|&&m| u32::from(m) >= 2 * t.lanes()) {
                    return Err(format!("{v}: lane {bad} of two {t}"));
                }
            }
            Splat(to, x) => {
                if !to.is_vector() {
                    return Err(format!("{v}: a splat to {to}"));
                }
                self.of(b, pos, *x, to.elem(), "the element")?;
            }
            Reduce(_, x) => {
                let t = self.operand(b, pos, *x)?;
                if !t.is_vector() || !t.is_int() {
                    return Err(format!("{v}: a reduction of {t}"));
                }
            }
            Lookup(_, x) => {
                let t = self.operand(b, pos, *x)?;
                if t.is_vector() || !t.is_int() {
                    return Err(format!("{v}: a table index of {t}"));
                }
            }
            Load { addr, .. } | Mark { addr, .. } | Ldxr { addr, .. } | Ldxp { addr, .. } => {
                self.of(b, pos, *addr, i64, "the address")?
            }
            Store { addr, value, .. } => {
                self.of(b, pos, *addr, i64, "the address")?;
                self.operand(b, pos, *value)?;
            }
            AtomicRmw { addr, value, .. } => {
                self.of(b, pos, *addr, i64, "the address")?;
                self.operand(b, pos, *value)?;
            }
            CmpXchg { addr, expected, new } => {
                self.of(b, pos, *addr, i64, "the address")?;
                self.same(b, pos, *expected, *new)?;
            }
            Stxr { addr, value, .. } => {
                self.of(b, pos, *addr, i64, "the address")?;
                self.of(b, pos, *value, i64, "the value")?;
            }
            Stxp { addr, lo, hi, .. } => {
                self.of(b, pos, *addr, i64, "the address")?;
                self.of(b, pos, *lo, i64, "the low half")?;
                self.of(b, pos, *hi, i64, "the high half")?;
            }
            CallIndirect { target, .. } => self.of(b, pos, *target, i64, "the target")?,
        }
        Ok(())
    }

    fn term(&self, b: BlockId, end: usize, term: &Term) -> Result<(), String> {
        match term {
            Term::Branch { cond, .. } => self.of(b, end, *cond, Type::I1, "the condition")?,
            Term::Switch { value, .. } | Term::IndirectJump(value) => {
                self.of(b, end, *value, Type::I64, "the target")?
            }
            Term::Jump(_) | Term::Return | Term::Trap { .. } => {}
        }
        for e in term.edges() {
            if let Dest::Block(to) = e.to
                && to.0 as usize >= self.f.block_count()
            {
                return Err(format!("an edge to {to}, which does not exist"));
            }
        }
        Ok(())
    }
}

/// `t` must be of integer elements.
fn int(t: Type, v: Value) -> Result<(), String> {
    if t.is_int() { Ok(()) } else { Err(format!("{v}: an integer operation of {t}")) }
}

/// `t` must be of float elements.
fn float(t: Type, v: Value) -> Result<(), String> {
    if t.is_float() { Ok(()) } else { Err(format!("{v}: a float operation of {t}")) }
}

/// `lane` must be an element of the vector type `t`.
fn lane_of(t: Type, lane: u8, v: Value) -> Result<(), String> {
    if t.is_vector() && u32::from(lane) < t.lanes() { Ok(()) } else { Err(format!("{v}: lane {lane} of {t}")) }
}

pub(crate) fn verify(f: &Function) -> Result<(), VerifyError> {
    let mut at = HashMap::new();
    for (id, b) in f.blocks() {
        for (pos, &v) in b.insts.iter().enumerate() {
            at.insert(v, (id, pos));
        }
    }
    let checker = Checker { f, at };
    for (id, b) in f.blocks() {
        let fail = |what: String| VerifyError { function: f.name(), block: id, what };
        for (pos, &v) in b.insts.iter().enumerate() {
            checker.inst(id, pos, v).map_err(fail)?;
        }
        let term = b.term.as_ref().ok_or_else(|| fail("the block has no end".into()))?;
        checker.term(id, b.insts.len(), term).map_err(fail)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn catches_each_kind_of_fault() {
        let mut f = Function::new(0x1000);
        let b = f.start;
        let x = f.push(b, Op::Get(Loc::X(1)));
        let c = f.push(b, Op::Const { ty: Type::I32, value: 1 });
        f.push(b, Op::Bin(BinOp::Add, x, c));
        f.terminate(b, Term::Return);
        assert!(f.verify().unwrap_err().what.contains("is i64 and"));

        let mut f = Function::new(0x1000);
        let b0 = f.start;
        let b1 = f.add_block(0x1004);
        let x = f.push(b0, Op::Get(Loc::X(1)));
        f.terminate(b0, Term::Jump(Edge::new(Dest::Block(b1), false)));
        f.push(b1, Op::Set(Loc::X(0), x));
        f.terminate(b1, Term::Return);
        assert!(f.verify().unwrap_err().what.contains("used only in its own block"));

        let mut f = Function::new(0x1000);
        let b = f.start;
        f.terminate(b, Term::Jump(Edge::new(Dest::Block(BlockId(9)), false)));
        assert!(f.verify().unwrap_err().what.contains("does not exist"));

        let mut f = Function::new(0x1000);
        f.push(f.start, Op::Const { ty: Type::I8, value: 0x100 });
        f.terminate(f.start, Term::Return);
        assert!(f.verify().unwrap_err().what.contains("does not fit"));

        let f = Function::new(0x1000);
        assert!(f.verify().unwrap_err().what.contains("no end"));

        let mut f = Function::new(0x1000);
        f.push(f.start, Op::Const { ty: Type::F32, value: 0 });
        f.terminate(f.start, Term::Return);
        assert!(f.verify().unwrap_err().what.contains("constants are integers"));

        let mut f = Function::new(0x1000);
        let v = f.push(f.start, Op::Get(Loc::V(3)));
        f.push(f.start, Op::Bitcast(Type::Vec(2, Elem::F32), v));
        f.terminate(f.start, Term::Return);
        assert!(f.verify().unwrap_err().what.contains("a bitcast"));

        let mut f = Function::new(0x1000);
        let v = f.push(f.start, Op::Get(Loc::V(3)));
        let x = f.push(f.start, Op::Bitcast(Type::Vec(4, Elem::F32), v));
        f.push(f.start, Op::Extract(x, 4));
        f.terminate(f.start, Term::Return);
        assert!(f.verify().unwrap_err().what.contains("lane 4"));

        let mut f = Function::new(0x1000);
        let v = f.push(f.start, Op::Get(Loc::V(3)));
        f.push(f.start, Op::Bin(BinOp::Add, v, v));
        let x = f.push(f.start, Op::Bitcast(Type::Vec(2, Elem::F64), v));
        f.push(f.start, Op::Bin(BinOp::Add, x, x));
        f.terminate(f.start, Term::Return);
        assert!(f.verify().unwrap_err().what.contains("an integer operation"));
    }
}
