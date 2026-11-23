//! Which locations the writer moves between their slots and the context, and where.
//!
//! The guest state lives in the context (`Ctx`) between functions, and in a slot per location (an `alloca`, which LLVM
//! makes a register) inside one. The two are synced where the state leaves the function or goes to the host (a call,
//! an SVC, a return, a tail call, a trap, an indirect jump), and where it comes back (the entry, after a call or SVC).
//! Syncing every location at each such point is correct but costs a load or a store per location, at every call. Two
//! dataflow passes find the ones that matter:
//!
//! - **dirty** (forwards, may): the slots that may hold a value the context does not, written since the last sync.
//!   Only those are spilled; a call leaves none dirty (it spilled them, and its own writes are in the context).
//! - **read** (backwards, may): the slots whose value is read before they are written: by a [`Op::Get`], or by a
//!   later spill (a dirty slot). Only those are reloaded, at the entry (of a split function's piece: what any of its
//!   entry blocks reads) and after a call.
//!
//! A fast path's helper ([`Op::Checked`]) is a pure function of its arguments, not a call of guest code: it neither
//! exposes nor changes the state, so it syncs nothing.
//!
//! A spill reads only slots that are dirty, and a dirty slot was written, or reloaded because a later spill reads
//! it: no spill reads a slot that holds nothing.
//!
//! A guest call (BL, BLR) keeps the calling convention's callee-saved registers, X19 to X29 and SP, as the old lifter
//! does (its sync after a call reloads X0 to X18 and X30 alone): their slots still hold their values after the call,
//! so they are not reloaded; one that is read after the call must hold its value before it instead. An SVC keeps
//! nothing (the host may write any register), nor does a host call with the context (a hook's callback, an entry
//! hook). `Options::callee_saved` off syncs every location at a call.

use mir::{BlockId, Dest, Function, Loc, Op, Value};
use std::collections::HashMap;

/// The locations as bits of a `u128`.
#[derive(Clone)]
pub(crate) struct LocBits {
    all: Vec<Loc>,
}

impl LocBits {
    pub(crate) fn new() -> LocBits {
        LocBits { all: Loc::all().collect() }
    }

    fn bit(&self, l: Loc) -> u128 {
        l.bit()
    }

    /// The locations of a set, in [`Loc::all`]'s order.
    pub(crate) fn locs(&self, set: u128) -> Vec<Loc> {
        self.all.iter().copied().filter(|l| set & l.bit() != 0).collect()
    }
}

/// What is spilled before and reloaded after each call or SVC.
pub(crate) type Around = HashMap<Value, (Vec<Loc>, Vec<Loc>)>;

/// Where the writer syncs which locations.
pub(crate) struct Sync {
    /// Reloaded at the entry.
    pub entry: Vec<Loc>,
    /// Spilled before each call or SVC, and reloaded after it.
    pub around: Around,
    /// Spilled where each block's state leaves the function (its exits and its edges' tail calls and traps).
    pub exit: Vec<Vec<Loc>>,
}

/// How the function passes guest registers in machine registers ([`crate::regs`]): whether its own body takes them so
/// (a register body: [`crate::regs::ARGS`] come in as its arguments, [`crate::regs::RETS`] go out as its value), and
/// which of the functions it calls directly it calls so.
pub(crate) struct RegSync<'a> {
    /// Its body is a register body.
    pub body: bool,
    /// A direct call of the function at this entry: passes registers, and leaves what its summary says it does not
    /// write in the caller's slots (`None`: a call through the context).
    pub target: &'a dyn Fn(u64) -> Option<mir::Summary>,
}

pub(crate) fn sync(f: &Function, callee_saved: bool, reg: &RegSync<'_>) -> Sync {
    let bits = LocBits::new();
    let mask = |locs: &[Loc]| locs.iter().fold(0u128, |acc, &l| acc | bits.bit(l));
    let (args, rets) = (mask(&crate::regs::ARGS), mask(&crate::regs::RETS));
    let reg_call = |op: &Op| match *op {
        Op::Call { target } => (reg.target)(target),
        _ => None,
    };
    let nb = f.block_count();
    let block = |b: usize| f.block(BlockId(b as u32));
    let term = |b: usize| block(b).term.as_ref().expect("a verified function");
    let succs: Vec<Vec<usize>> = (0..nb)
        .map(|b| {
            term(b)
                .edges()
                .iter()
                .filter_map(|e| match e.to {
                    Dest::Block(t) => Some(t.0 as usize),
                    _ => None,
                })
                .collect()
        })
        .collect();
    let mut preds = vec![Vec::new(); nb];
    for (b, ss) in succs.iter().enumerate() {
        for &s in ss {
            preds[s].push(b);
        }
    }
    let exits: Vec<bool> = (0..nb).map(|b| term(b).exposes_state()).collect();
    let start = f.start.0 as usize;

    // dirty, forwards
    // (after a call that passes registers, what the callee neither reads nor writes stays dirty (it was not spilled),
    // and the registers it returns and may have written are newer than the context; after any other, none is: the
    // callee wrote the context)
    let after_call = |op: &Op, d: u128| match reg_call(op) {
        Some(s) => (d & !(s.reads | s.writes)) | (rets & s.writes),
        None => 0,
    };
    let dirty_through = |b: usize, mut d: u128| -> u128 {
        for &v in &block(b).insts {
            match f.inst(v).op {
                Op::Set(loc, _) => d |= bits.bit(loc),
                ref op if op.exposes_state() => d = after_call(op, d),
                _ => {}
            }
        }
        d
    };
    let mut dirty_in = vec![0u128; nb];
    let mut dirty_out = vec![0u128; nb];
    let mut changed = true;
    while changed {
        changed = false;
        for b in 0..nb {
            // (the entry adds nothing dirty: its slots were just reloaded, or a register body's arguments came as the
            // context holds them; a loop back to it does)
            let din = preds[b].iter().fold(0, |acc, &p| acc | dirty_out[p]);
            let dout = dirty_through(b, din);
            if din != dirty_in[b] || dout != dirty_out[b] {
                dirty_in[b] = din;
                dirty_out[b] = dout;
                changed = true;
            }
        }
    }

    // read, backwards
    let read_out = |b: usize, read_in: &[u128]| -> u128 {
        let mut r = succs[b].iter().fold(0, |acc, &s| acc | read_in[s]);
        if exits[b] {
            r |= dirty_out[b];
            // (a register body's exits read the registers they pass on: its value, a register tail call's arguments)
            if reg.body {
                r |= args;
            }
        }
        r
    };
    // (the dirty set before each instruction of a block, for the calls' spills)
    let dirty_before = |b: usize| -> Vec<u128> {
        let mut d = dirty_in[b];
        let mut out = Vec::with_capacity(block(b).insts.len());
        for &v in &block(b).insts {
            out.push(d);
            match f.inst(v).op {
                Op::Set(loc, _) => d |= bits.bit(loc),
                ref op if op.exposes_state() => d = after_call(op, d),
                _ => {}
            }
        }
        out
    };
    let dirty_at: Vec<Vec<u128>> = (0..nb).map(dirty_before).collect();
    // (what a guest call gives back as it was)
    let kept =
        if callee_saved { (19..=29).map(|n| bits.bit(Loc::X(n))).fold(bits.bit(Loc::Sp), |acc, b| acc | b) } else { 0 };
    let read_through = |b: usize, mut r: u128, around: Option<&mut Around>| -> u128 {
        let mut around = around;
        for (i, &v) in block(b).insts.iter().enumerate().rev() {
            match f.inst(v).op {
                Op::Get(loc) => r |= bits.bit(loc),
                Op::Set(loc, _) => r &= !bits.bit(loc),
                ref op if op.exposes_state() => {
                    let keeps = if op.keeps_callee_saved() { kept } else { 0 };
                    // (a call that passes registers: what the callee reads or writes spilled (it reads its arguments
                    // as the context holds them, and what it does not write must be there as it was), those of its
                    // arguments passed, and of what it writes only what it does not return reloaded; the rest stays in
                    // the slots. Any other call reads everything and may write everything)
                    let (touched, written, passed, returned) = match reg_call(op) {
                        Some(s) => (s.reads | s.writes, s.writes, args & (s.reads | s.writes), rets & s.writes),
                        None => (mir::Loc::ALL_BITS, mir::Loc::ALL_BITS, 0, 0),
                    };
                    let spill = dirty_at[b][i] & touched;
                    let killed = written & !keeps;
                    if let Some(a) = around.as_deref_mut() {
                        a.insert(v, (bits.locs(spill), bits.locs(r & killed & !returned)));
                    }
                    r = spill | passed | (r & !killed);
                }
                _ => {}
            }
        }
        r
    };
    let mut read_in = vec![0u128; nb];
    let mut changed = true;
    while changed {
        changed = false;
        for b in (0..nb).rev() {
            let r = read_through(b, read_out(b, &read_in), None);
            if r != read_in[b] {
                read_in[b] = r;
                changed = true;
            }
        }
    }

    let mut around = HashMap::new();
    for b in 0..nb {
        read_through(b, read_out(b, &read_in), Some(&mut around));
    }
    // (a piece of a split function may be entered at any of its entries: what any of them reads)
    let mut entry = f.entries.iter().fold(read_in[start], |acc, b| acc | read_in[b.0 as usize]);
    if reg.body {
        entry &= !args; // (they come in as the body's arguments)
    }
    Sync { entry: bits.locs(entry), around, exit: (0..nb).map(|b| bits.locs(dirty_out[b])).collect() }
}
