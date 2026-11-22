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
                if value & !ty.mask() != 0 {
                    return Err(format!("{v}: {value:#x} does not fit {ty}"));
                }
            }
            Get(_) | Fence | Clrex | Counter | Call { .. } | Svc { .. } => {}
            Set(loc, x) => self.of(b, pos, *x, loc.ty(), &format!("the value set to {loc},"))?,
            Bin(_, x, y) => {
                self.same(b, pos, *x, *y)?;
            }
            Un(_, x) => {
                self.operand(b, pos, *x)?;
            }
            Cmp(_, x, y) => {
                self.same(b, pos, *x, *y)?;
            }
            Select(c, x, y) => {
                self.of(b, pos, *c, Type::I1, "the condition")?;
                self.same(b, pos, *x, *y)?;
            }
            Cast(cast, to, x) => {
                let from = self.operand(b, pos, *x)?;
                let ok = match cast {
                    crate::Cast::Zext | crate::Cast::Sext => to.bits() > from.bits(),
                    crate::Cast::Trunc => to.bits() < from.bits(),
                };
                if !ok {
                    return Err(format!("{v}: {cast:?} of {from} to {to}"));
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
    }
}
