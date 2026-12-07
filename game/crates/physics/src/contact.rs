//! The contact set-up of the solver (`kernels/physics_contact.c`): `f_81779980`. Its arguments: x0 bit 0 (only body A
//! moves), the step's constants (x1), the manifold (x2), the body pair (x3), the masses (x4), two solver bits (w5),
//! the two bodies' pointer pairs (x6, x7), the sum of the pair's last impulses (s0), and six on the stack at entry
//! (four bytes, the record's size, the record's address). It writes the solver record, the pair cache's rows and on
//! one path a byte of the contact property record, and returns nothing; its two callers read no scratch register or
//! flag of it before writing it (one reads s8's low 32 bits, which the routine preserves). Its frame (0x1e0 bytes): the
//! kernel is given the stack pointer and declines an input or an output there itself; nothing reads what it leaves
//! there after the return.
//!
//! The kernel writes no guest memory: it returns the stores to make (each accepted by [`crate::store`]: in the
//! window, outside the game's image), and the hook makes them in order. It declines the pairs the world's contact
//! modifiers apply to (game code through a table).

use core::cell::Cell;
use core::ffi::c_int;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::mem::span;
use native_hook::{Regs, Stock};

use crate::ffi::{self, CONTACT_STORE_BYTES, ContactCall, ContactOut, ContactStore};
use crate::layout::{
    CACHE_ROW, CACHE_ROWS, CACHE_ROWS_BYTES, CONTACT_BODY_A_X, CONTACT_BODY_B_X, CONTACT_FN, CONTACT_IMPULSE_V,
    CONTACT_MANIFOLD_X, CONTACT_MASSES_X, CONTACT_ONE_BODY_X, CONTACT_PAIR_X, CONTACT_SOLVER_BITS_X, CONTACT_STEP_X,
    EXTRAS_HEAD, EXTRAS_RECORD, EXTRAS_TAIL, MANIFOLD_COUNT, MANIFOLD_REF, MASSES_CACHE, RECORD_FRICTION,
    RECORD_HEADER, RECORD_ROW, REF_FLAG, STACK_ARGS, STACK_BLOCK_SIZE, STACK_EXTRAS, STACK_FLAG_12, STACK_FRICTION,
    STACK_OUT, STACK_RECORD_FLAG,
};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// The six stack arguments at entry (`sp`): the four bytes, the record's size, the record's address.
struct StackArgs {
    record_flag: u32,
    extras: u32,
    friction: u32,
    flag_12: u32,
    block_size: u32,
    out: u64,
}

fn stack_args(sp: u64) -> Option<StackArgs> {
    let s = span(sp, STACK_ARGS)?;
    Some(StackArgs {
        record_flag: s.ld8(STACK_RECORD_FLAG),
        extras: s.ld8(STACK_EXTRAS),
        friction: s.ld8(STACK_FRICTION),
        flag_12: s.ld8(STACK_FLAG_12),
        block_size: s.ld32(STACK_BLOCK_SIZE),
        out: s.ld64(STACK_OUT),
    })
}

/// The record's bytes for `n` points, the friction byte and the extras byte (the kit's SPEC.md section 9).
fn record_bytes(n: usize, friction: u32, extras: u32) -> usize {
    let mut l = RECORD_HEADER + RECORD_ROW * n;
    if friction != 0 {
        l += RECORD_FRICTION;
    }
    if extras != 0 {
        l += EXTRAS_HEAD;
        l += (0..5).filter(|&b| extras >> b & 1 != 0).map(|b| EXTRAS_RECORD[b]).sum::<usize>();
        if extras >= 0x20 {
            l += EXTRAS_TAIL;
        }
    }
    l
}

/// The kernel's stores made and marked in order.
fn make_stores<const CHECK: bool>(o: &ContactOut) {
    let n = usize::try_from(o.nstores).unwrap_or(0).min(o.store.len());
    for s in &o.store[..n] {
        let ContactStore { at, len, off } = *s;
        let (len, off) = (len as usize, off as usize);
        if len == 0 || off + len > CONTACT_STORE_BYTES {
            continue;
        }
        // (accepted by the kernel's store resolver: in the window, outside the image)
        if let Some(p) = crate::guest::<CHECK, false>(at, len as u64) {
            // SAFETY: `p` is the host pointer of the len guest bytes at `at`; the bytes are the kernel's, apart.
            unsafe { core::ptr::copy_nonoverlapping(o.bytes[off..].as_ptr(), p, len) };
            whole::mark::<CHECK>(at, len as u64);
        }
    }
}

/// `f_81779980`.
pub(crate) struct Contact;

impl Whole for Contact {
    const PIECE: Piece = Piece::Contact;
    const FN: u64 = CONTACT_FN;
    /// (the kernel is given the stack pointer: it declines the frame's overlaps itself)
    const FRAME: u64 = 0;
    /// (its frame, the stack pointer aligned down to 32 within it)
    const STACK: u64 = 0x1e0;
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    /// (not wired: lib.rs's `UNWIRED`)
    fn stock() -> Option<&'static Stock> {
        None
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let a = stack_args(c.x[31]).ok_or(Reason::Range)?;
        let call = ContactCall {
            step: c.x[CONTACT_STEP_X],
            manifold: c.x[CONTACT_MANIFOLD_X],
            pair: c.x[CONTACT_PAIR_X],
            masses: c.x[CONTACT_MASSES_X],
            body_a: c.x[CONTACT_BODY_A_X],
            body_b: c.x[CONTACT_BODY_B_X],
            out: a.out,
            stack: c.x[31],
            one_body: (c.x[CONTACT_ONE_BODY_X] & 1) as u32,
            solver_bits: (c.x[CONTACT_SOLVER_BITS_X] & 3) as u32,
            impulse_sum: c.vreg[CONTACT_IMPULSE_V][0] as u32,
            record_flag: a.record_flag,
            extras: a.extras,
            friction: a.friction,
            flag_12: a.flag_12,
            block_size: a.block_size,
            fz: crate::fz(c.fpcr) as c_int,
            range: crate::range::<CHECK, false>,
            store: crate::store::<CHECK>,
        };
        // SAFETY: integers and byte arrays: all zero bytes is a valid answer.
        let mut o: ContactOut = unsafe { core::mem::zeroed() };
        let mut why: c_int = 0;
        // SAFETY: the call's resolvers check every guest range the kernel reads; it writes only `o` and `why`.
        if unsafe { ffi::physics_contact(&call, &raw mut o, &mut why) } != 1 {
            return Err(Reason::Kernel(why));
        }
        make_stores::<CHECK>(&o);
        Ok(Done::default())
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        // (check mode's snapshot, before the routine runs: its reads are probes, never loads)
        let mut v = Vec::new();
        let m = entry.x[CONTACT_MANIFOLD_X];
        if let (Some(a), Some(n)) =
            (stack_args(entry.x[31]), crate::probe32::<true, false>(m.wrapping_add(MANIFOLD_COUNT)))
        {
            let n = n as i32;
            if (1..=4).contains(&n) {
                let l = record_bytes(n as usize, a.friction, a.extras);
                v.push(Region { at: a.out, n: l, what: "the solver record" });
            }
        }
        // (the cache's C0 and C1, and C2 with friction; the property record's byte only on a friction path)
        let friction = stack_args(entry.x[31]).is_some_and(|a| a.friction != 0);
        if let Some(j) = crate::probe64::<true, false>(entry.x[CONTACT_MASSES_X].wrapping_add(MASSES_CACHE)) {
            let n = if friction { CACHE_ROWS_BYTES } else { CACHE_ROWS_BYTES - CACHE_ROW };
            v.push(Region { at: j.wrapping_add(CACHE_ROWS), n, what: "the pair cache's rows" });
        }
        if let Some(r) = crate::probe64::<true, false>(m.wrapping_add(MANIFOLD_REF))
            && r != 0
            && friction
        {
            v.push(Region { at: r.wrapping_add(REF_FLAG), n: 1, what: "the property record's flag byte" });
        }
        v
    }
}

/// `physics.contact` (entry, can return), first in `f_81779980`.
pub(crate) fn on_contact(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Contact>(cx)
}
