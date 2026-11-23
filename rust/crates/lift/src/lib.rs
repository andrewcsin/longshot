//! The function builder: one function of a [`plan::Plan`] (the discovery's) and its instructions from the
//! [`image::Image`], as a [`mir::Function`].
//!
//! It decides what the old lifter's emit_function decided (third_party/a64-kit/lift/a64_lift.py), as control flow
//! instead of C text:
//! - a block starts at the entry, at every branch target inside the function, after every conditional branch, and
//!   where code resumes after an instruction that does not fall through;
//! - control reaching an address of the function that is no other function's entry (or is its own) goes to that
//!   block, polling first when it goes back (to an address at or below the branch's: nx2/poll.py's back edges);
//!   reaching another entry is a tail call of it (through any PLT stubs: the function they jump to); reaching
//!   anything else stops the guest there;
//! - BL and BLR write X30 first (BLR reads its target before), and call; RET returns; a BR with a recovered table is a
//!   switch over it, any other BR an indirect jump; SVC calls the host and goes on;
//! - an instruction that does not decode, or that the semantics call undefined, stops the guest, as the old lifter's
//!   untranslated words do.
//!
//! A function with an instruction the semantics do not cover yet, or that the plan leaves to the old lifter, is
//! [`Skip`]ped: the old lifter writes it.

use a64::{Flow, Insn};
use mir::{BlockId, Dest, Edge, Function, Loc, Op, Pred, Term, Type};
use plan::Plan;
use std::collections::{BTreeMap, BTreeSet};

/// Why a function is left to the old lifter.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Skip {
    /// The plan says so (C it alone splices into the function: a site's text, a patch).
    OldOnly(String),
    /// An instruction of it has no semantics here yet.
    Unsupported {
        /// The instruction's address.
        pc: u64,
        /// Which form.
        what: &'static str,
    },
    /// The plan has no function at this entry.
    NoFunction,
}

/// The program the builder lifts from: the plan's functions and the image's instructions.
pub struct Program<'a> {
    image: &'a image::Image,
    plan: &'a Plan,
}

impl<'a> Program<'a> {
    /// The program of this image and plan.
    pub fn new(image: &'a image::Image, plan: &'a Plan) -> Program<'a> {
        Program { image, plan }
    }

    /// The function PLT stubs lead to from `t` (a64_lift's callee: at most four stubs deep).
    pub fn callee(&self, mut t: u64) -> u64 {
        for _ in 0..4 {
            match self.plan.plt.get(&t) {
                Some(stub) => t = stub.target,
                None => break,
            }
        }
        t
    }

    /// The function at `entry` as mid IR, or why the old lifter writes it.
    pub fn lift(&self, entry: u64) -> Result<Function, Skip> {
        if let Some(why) = self.plan.old_only.get(&entry) {
            return Err(Skip::OldOnly(why.clone()));
        }
        let func = self.plan.functions.get(&entry).ok_or(Skip::NoFunction)?;
        if let Some(stub) = self.plan.plt.get(&entry) {
            return Ok(self.plt_stub(entry, stub));
        }
        Builder::new(self, entry, func).build()
    }

    /// Everything [`Program::lift`] reads to build the function at `entry`, written out: its instructions' addresses
    /// and words, its labels, its jump tables and devirtualised calls, and of each address its code may go to (a
    /// branch's, a call's, a table's target, the next instruction) whether that is an entry, the function a call there
    /// reaches through the PLT, and that function's setjmp return addresses; a PLT stub's record. Two functions with
    /// the same text lift to the same IR, so a function's key is this text's hash, and a change elsewhere in the
    /// program (another function's code, an entry far away) leaves it as it was.
    pub fn inputs(&self, entry: u64) -> String {
        use std::fmt::Write as _;
        let mut s = String::new();
        let Some(func) = self.plan.functions.get(&entry) else { return s };
        let _ = write!(s, "{entry:x} old={:?} labels={:?} plt={:?}", self.plan.old_only.get(&entry), func.labels, {
            self.plan.plt.get(&entry).map(|p| (p.target, p.slot, self.callee(p.target)))
        });
        let mut targets = BTreeSet::new();
        for pc in func.pcs() {
            let w = self.image.insn(pc).unwrap_or(0);
            let _ = write!(s, " {pc:x}:{w:08x}");
            targets.extend([pc, pc + 4]);
            match a64::decode(w).map(|i| i.flow()) {
                Some(Flow::Jump { offset } | Flow::CondJump { offset } | Flow::Call { offset }) => {
                    targets.insert(pc.wrapping_add(offset as u64));
                }
                Some(Flow::JumpReg) => {
                    if let Some(t) = self.plan.jump_tables.get(&pc) {
                        let _ = write!(s, " jt={t:x?}");
                        targets.extend(t.iter().copied());
                    }
                }
                Some(Flow::CallReg) => {
                    if let Some(&u) = self.plan.devirt.get(&pc) {
                        let _ = write!(s, " devirt={u:x}");
                        targets.insert(u);
                    }
                }
                _ => {}
            }
        }
        for t in targets {
            let entry = self.plan.entries.contains(&t);
            let callee = self.callee(t);
            if entry || callee != t {
                let owned = self.plan.setjmp_owners.get(&callee);
                let called = u8::from(self.plan.entries.contains(&callee));
                let _ = write!(s, " ->{t:x}:{}:{callee:x}:{called}:{owned:x?}", u8::from(entry));
            }
        }
        s
    }

    /// A PLT stub reached indirectly: X16 its GOT slot, X17 its target, as the stub leaves them, then its target.
    fn plt_stub(&self, entry: u64, stub: &plan::Plt) -> Function {
        let mut f = Function::new(entry);
        let b = f.start;
        let slot = f.push(b, Op::Const { ty: Type::I64, value: u128::from(stub.slot) });
        f.push(b, Op::Set(Loc::X(16), slot));
        let target = f.push(b, Op::Const { ty: Type::I64, value: u128::from(stub.target) });
        f.push(b, Op::Set(Loc::X(17), target));
        f.terminate(b, Term::Jump(Edge::new(Dest::Tail(self.callee(stub.target)), false)));
        f
    }
}

/// One instruction that falls through, as a function of its own at `pc` that runs it and returns: what the semantics
/// checks run against an emulator. `None` for a branch or a trap, or an instruction the semantics do not cover or call
/// undefined.
pub fn single(word: u32, pc: u64) -> Option<Function> {
    let insn = a64::decode(word)?;
    if insn.flow() != Flow::Next {
        return None;
    }
    let mut f = Function::new(pc);
    let b = f.start;
    sem::lower(&mut f, b, pc, &insn).ok()?;
    f.terminate(b, Term::Return);
    Some(f)
}

struct Builder<'p, 'a> {
    program: &'p Program<'a>,
    entry: u64,
    pcs: Vec<u64>,
    body: BTreeSet<u64>,
    f: Function,
    blocks: BTreeMap<u64, BlockId>,
}

impl<'p, 'a> Builder<'p, 'a> {
    fn new(program: &'p Program<'a>, entry: u64, func: &plan::Function) -> Builder<'p, 'a> {
        let pcs: Vec<u64> = func.pcs().collect();
        let body = pcs.iter().copied().collect();
        Builder { program, entry, pcs, body, f: Function::new(entry), blocks: BTreeMap::new() }
    }

    fn word(&self, pc: u64) -> u32 {
        // (a discovered instruction is in the image's code: the discovery read it from there)
        self.program.image.insn(pc).unwrap_or(0)
    }

    /// Where control goes inside the function from each instruction (branch targets, the next one after a branch).
    fn starts(&self) -> BTreeSet<u64> {
        let mut starts = BTreeSet::from([self.entry]);
        let mut falls = true;
        for &pc in &self.pcs {
            if !falls || !self.body.contains(&pc.wrapping_sub(4)) {
                starts.insert(pc);
            }
            let flow = a64::decode(self.word(pc)).map_or(Flow::Trap, |i| i.flow());
            falls = !matches!(flow, Flow::Jump { .. } | Flow::JumpReg | Flow::Return | Flow::Trap);
            match flow {
                Flow::Jump { offset } => {
                    starts.insert(pc.wrapping_add(offset as u64));
                }
                Flow::CondJump { offset } => {
                    starts.insert(pc.wrapping_add(offset as u64));
                    starts.insert(pc + 4);
                }
                Flow::JumpReg => {
                    if let Some(targets) = self.program.plan.jump_tables.get(&pc) {
                        starts.extend(targets.iter().copied());
                    }
                }
                _ => {}
            }
        }
        starts.retain(|pc| self.body.contains(pc));
        starts
    }

    /// The edge for control reaching `t` from the instruction at `from`.
    fn transfer(&self, from: u64, t: u64) -> Edge {
        let entries = &self.program.plan.entries;
        if self.body.contains(&t) && (!entries.contains(&t) || t == self.entry) {
            let b = self.blocks[&t];
            Edge::new(Dest::Block(b), t <= from)
        } else if entries.contains(&t) {
            Edge::new(Dest::Tail(self.program.callee(t)), false)
        } else {
            Edge::new(Dest::BadTarget(t), false)
        }
    }

    fn build(mut self) -> Result<Function, Skip> {
        let starts = self.starts();
        for &pc in &starts {
            let b = if pc == self.entry { self.f.start } else { self.f.add_block(pc) };
            self.blocks.insert(pc, b);
        }
        let mut cur: Option<BlockId> = None;
        for i in 0..self.pcs.len() {
            let pc = self.pcs[i];
            if let Some(&b) = self.blocks.get(&pc) {
                if let Some(prev) = cur
                    && !self.f.is_terminated(prev)
                {
                    let e = self.transfer(pc - 4, pc);
                    self.f.terminate(prev, Term::Jump(e));
                }
                cur = Some(b);
            }
            let Some(b) = cur else {
                continue; // (no block reaches this instruction from above, and nothing branches to it)
            };
            if self.f.is_terminated(b) {
                continue;
            }
            self.instruction(b, pc)?;
            let next_is_ours = self.pcs.get(i + 1) == Some(&(pc + 4));
            if !self.f.is_terminated(b) && !next_is_ours {
                let e = self.transfer(pc, pc + 4);
                self.f.terminate(b, Term::Jump(e));
            }
        }
        if let Some(b) = cur
            && !self.f.is_terminated(b)
        {
            let last = *self.pcs.last().expect("a function has an instruction");
            let e = self.transfer(last, last + 4);
            self.f.terminate(b, Term::Jump(e));
        }
        Ok(self.f)
    }

    fn instruction(&mut self, b: BlockId, pc: u64) -> Result<(), Skip> {
        let word = self.word(pc);
        let Some(insn) = a64::decode(word) else {
            self.f.terminate(b, Term::Trap { pc, word });
            return Ok(());
        };
        let entries = &self.program.plan.entries;
        match insn.flow() {
            Flow::Next => match sem::lower(&mut self.f, b, pc, &insn) {
                Ok(()) => {}
                Err(sem::Fault::Undefined) => self.f.terminate(b, Term::Trap { pc, word }),
                Err(sem::Fault::Unsupported(what)) => return Err(Skip::Unsupported { pc, what }),
            },
            Flow::Jump { offset } => {
                let e = self.transfer(pc, pc.wrapping_add(offset as u64));
                self.f.terminate(b, Term::Jump(e));
            }
            Flow::CondJump { offset } => {
                let cond = self.condition(b, pc, &insn);
                let then = self.transfer(pc, pc.wrapping_add(offset as u64));
                let otherwise = self.transfer(pc, pc + 4);
                self.f.terminate(b, Term::Branch { cond, then, otherwise });
            }
            Flow::Call { offset } => {
                let t = self.program.callee(pc.wrapping_add(offset as u64));
                if entries.contains(&t) {
                    self.set_link(b, pc);
                    match self.program.plan.setjmp_owners.get(&t) {
                        Some(owned) => {
                            let mut rets = [0u64; 4];
                            for (r, &a) in rets.iter_mut().zip(owned) {
                                *r = a;
                            }
                            self.f.push(b, Op::SetjmpCall { target: t, rets })
                        }
                        None => self.f.push(b, Op::Call { target: t }),
                    };
                } else {
                    self.f.terminate(b, Term::Trap { pc, word });
                }
            }
            Flow::CallReg => {
                let Insn::BranchReg { rn, .. } = insn else { unreachable!("a BLR") };
                let target = sem::Sem::new(&mut self.f, b, pc).x(rn);
                self.set_link(b, pc);
                let usual = self.program.plan.devirt.get(&pc).copied().filter(|u| entries.contains(u));
                self.f.push(b, Op::CallIndirect { target, usual: usual.map(|u| self.program.callee(u)) });
            }
            Flow::JumpReg => {
                let Insn::BranchReg { rn, .. } = insn else { unreachable!("a BR") };
                let value = sem::Sem::new(&mut self.f, b, pc).x(rn);
                let term = match self.program.plan.jump_tables.get(&pc) {
                    Some(targets) => {
                        let distinct: BTreeSet<u64> = targets.iter().copied().collect();
                        let cases = distinct.into_iter().map(|t| (t, self.transfer(pc, t))).collect();
                        Term::Switch { value, cases }
                    }
                    None => Term::IndirectJump(value),
                };
                self.f.terminate(b, term);
            }
            Flow::Return => self.f.terminate(b, Term::Return),
            Flow::Svc => {
                let Insn::Svc { imm } = insn else { unreachable!("an SVC") };
                self.f.push(b, Op::Svc { imm });
            }
            Flow::Trap => self.f.terminate(b, Term::Trap { pc, word }),
        }
        Ok(())
    }

    fn set_link(&mut self, b: BlockId, pc: u64) {
        let ret = self.f.push(b, Op::Const { ty: Type::I64, value: u128::from(pc + 4) });
        self.f.push(b, Op::Set(Loc::X(30), ret));
    }

    /// A conditional branch's condition: B.cond's, CBZ's (the register against zero), TBZ's (one bit).
    fn condition(&mut self, b: BlockId, pc: u64, insn: &Insn) -> mir::Value {
        let mut s = sem::Sem::new(&mut self.f, b, pc);
        match *insn {
            Insn::BCond { cond, .. } => s.cond(cond),
            Insn::Cbz { sf, nonzero, rt, .. } => {
                let x = s.read(rt, sf, false);
                let zero = s.konst(if sf { Type::I64 } else { Type::I32 }, 0);
                s.cmp(if nonzero { Pred::Ne } else { Pred::Eq }, x, zero)
            }
            Insn::Tbz { nonzero, rt, bit, .. } => {
                let x = s.x(rt);
                let mask = s.k64(1u64 << bit);
                let tested = s.bin(mir::BinOp::And, x, mask);
                let zero = s.k64(0);
                s.cmp(if nonzero { Pred::Ne } else { Pred::Eq }, tested, zero)
            }
            _ => unreachable!("a conditional branch"),
        }
    }
}

pub mod whole;

#[cfg(test)]
mod tests;
