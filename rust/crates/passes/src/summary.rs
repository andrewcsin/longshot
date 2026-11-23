//! What a lifted function does to the guest state ([`mir::Summary`]), for register calls (`llvm::regs`): its own code's
//! reads and writes ([`local`]), then through every function it calls directly ([`close`]).
//!
//! Its reads are the locations some path from its entry reads before writing them; a direct call or tail call reads
//! what the callee reads, and writes what it writes (its own writes before the call are not taken off the callee's
//! reads: a few more locations than the least, never fewer). A call through the context (an indirect call, an SVC, a
//! host call given the context, a setjmp owner's call) and an exit to the host (an indirect jump, a trap) read and
//! write everything.

use mir::{BlockId, Dest, Function, Loc, Op, Summary, Term};
use std::collections::{BTreeSet, HashMap};

/// A function's own code's part of its summary.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Local {
    /// Its own code's reads before writes, and writes.
    pub own: Summary,
    /// The functions it calls or tail-calls directly, by entry.
    pub callees: BTreeSet<u64>,
    /// It reaches the host, an SVC or an indirect call or jump: it reads and writes everything.
    pub opaque: bool,
}

impl Local {
    /// The union of two (a guest function lifted as several, a wrapper and its body).
    pub fn join(&mut self, o: &Local) {
        self.own.reads |= o.own.reads;
        self.own.writes |= o.own.writes;
        self.callees.extend(&o.callees);
        self.opaque |= o.opaque;
    }
}

/// The local summary of `f`'s code.
pub fn local(f: &Function) -> Local {
    let mut l = Local::default();
    let nb = f.block_count();
    let block = |b: usize| f.block(BlockId(b as u32));
    // (per block: what it reads before writing it, what it writes; then reads, backwards over the blocks)
    let mut used = vec![0u128; nb];
    let mut kill = vec![0u128; nb];
    let mut succs = vec![Vec::new(); nb];
    for b in 0..nb {
        let blk = block(b);
        let (mut g, mut k) = (0u128, 0u128);
        for &v in &blk.insts {
            match f.inst(v).op {
                Op::Get(loc) => g |= loc.bit() & !k,
                Op::Set(loc, _) => k |= loc.bit(),
                Op::Call { target } => {
                    l.callees.insert(target);
                }
                ref op if op.exposes_state() => l.opaque = true,
                _ => {}
            }
        }
        let term = blk.term.as_ref().expect("a verified function");
        match term {
            Term::IndirectJump(_) | Term::Switch { .. } | Term::Trap { .. } => l.opaque = true,
            _ => {}
        }
        for e in term.edges() {
            match e.to {
                Dest::Block(t) => succs[b].push(t.0 as usize),
                Dest::Tail(t) => {
                    l.callees.insert(t);
                }
                Dest::BadTarget(_) => l.opaque = true,
                Dest::Piece { .. } => {}
            }
        }
        used[b] = g;
        kill[b] = k;
        l.own.writes |= k;
    }
    let mut live_in = vec![0u128; nb];
    let mut changed = true;
    while changed {
        changed = false;
        for b in (0..nb).rev() {
            let out = succs[b].iter().fold(0u128, |acc, &s| acc | live_in[s]);
            let r = used[b] | (out & !kill[b]);
            if r != live_in[b] {
                live_in[b] = r;
                changed = true;
            }
        }
    }
    l.own.reads = live_in[f.start.0 as usize];
    for e in &f.entries {
        l.own.reads |= live_in[e.0 as usize];
    }
    if l.opaque {
        l.own = Summary::ALL;
    }
    l
}

/// Every function's summary through the functions it calls: a callee that is not among `locals` (the host's, a
/// stub) reads and writes everything.
pub fn close(locals: &HashMap<u64, Local>) -> HashMap<u64, Summary> {
    let mut out: HashMap<u64, Summary> = locals.iter().map(|(&e, l)| (e, l.own)).collect();
    // (callers of each function, for a worklist: a function's summary grows when one of its callees' does)
    let mut callers: HashMap<u64, Vec<u64>> = HashMap::new();
    let mut work: Vec<u64> = Vec::new();
    for (&e, l) in locals {
        if l.opaque || l.callees.iter().any(|c| !locals.contains_key(c)) {
            out.insert(e, Summary::ALL);
        }
        for &c in &l.callees {
            callers.entry(c).or_default().push(e);
        }
        work.push(e);
    }
    while let Some(e) = work.pop() {
        let s = out[&e];
        for &caller in callers.get(&e).map(Vec::as_slice).unwrap_or(&[]) {
            let c = out.get_mut(&caller).expect("a caller is lifted");
            let joined = Summary { reads: c.reads | s.reads, writes: c.writes | s.writes };
            if joined != *c {
                *c = joined;
                work.push(caller);
            }
        }
    }
    out
}

/// A summary as text, for a key: its reads and writes in hex.
pub fn key_text(s: &Summary) -> String {
    format!("{:x}/{:x}", s.reads, s.writes)
}

/// The locations of a set (for tests and logs).
pub fn locs(set: u128) -> Vec<Loc> {
    Loc::all().filter(|l| set & l.bit() != 0).collect()
}
