//! The game's message box: closed as its flows' `EventCloseMessageDialog` step closes it.
//!
//! The box is a layout object of the UI manager (`[[0x84c9e098]]`), found as the step finds it: the manager's table at
//! +0x48 gives the hash 0xf91df64d's index (its vtable +0x50), the manager's array (+0x10, count +0x8; an index out of
//! range is 0) the object, and the object's cast (its vtable +0x10) to the box's type (`[0x84ca1148]`, once its
//! one-time static init has run: the guard `[0x84ca1150]`) the box. The step's enter tail-calls
//! `f_80463610(x0 = [[0x84c9e908]], w1 = instant)`, which finds it so, closes it through its vtable's +0x30 (-1 played,
//! -4 at once), asks the box's second layout (0x8f87396d) to close too when it is up, and marks the message system's
//! own request bytes; the step's wait (`f_826859d0`) then reads the box's state (+0x1a6) and request (+0x1a5) bytes,
//! as [`shown`] does (build e0f3ccfa). (A lookup through `f_826caf30(manager, hash)` found no box in a conversation:
//! playtest, 2026-12-07.)

use guest::GameFn;

use super::{Caller, GameCallError, fixed};
use crate::mem;

/// The UI manager's holder: the pointer to the manager is at `[this]`.
const UI_MANAGER: u64 = 0x84c9_e098;
/// The box's type, for the cast: `[this]`.
const BOX_TYPE: u64 = 0x84ca_1148;
/// The box type's one-time static-init guard: `[this]` is the guard byte, bit 0 set once it has run.
const BOX_TYPE_GUARD: u64 = 0x84ca_1150;
/// The message box layout's hash.
const BOX_HASH: u64 = 0xf91d_f64d;
/// The message system's holder (`EventCloseMessageDialog`'s `x0` is `[[this]]`).
const MESSAGES: u64 = 0x84c9_e908;
/// `(messages, instant)`: the step's close.
const CLOSE: GameFn = GameFn(0x8046_3610);
/// The layout's state byte: 0 not shown, 1 opening, 2 shown, 3 closing.
const STATE: u64 = 0x1a6;
/// The layout's request byte, taken at its next update: more than 0 an open asked for.
const REQUEST: u64 = 0x1a5;

/// The message box layout, `None` when the UI has none now.
fn find(caller: &mut impl Caller) -> Result<Option<u64>, GameCallError> {
    let Some(mgr) = mem::read_ptr(UI_MANAGER, 0).and_then(|h| mem::read_ptr(h, 0)).filter(|&m| m != 0) else {
        return Ok(None);
    };
    // (the type's static init has not run: the game has made no box yet)
    let ready = mem::read_ptr(BOX_TYPE_GUARD, 0).and_then(|g| mem::read::<u8>(g, 0)).is_some_and(|b| b & 1 != 0);
    let Some(ty) = mem::read_ptr(BOX_TYPE, 0).filter(|_| ready) else { return Ok(None) };
    let Some(table) = mem::read_ptr(mgr, 0x48).filter(|&t| t != 0) else { return Ok(None) };
    let Some(index_of) = mem::read_ptr(table, 0).and_then(|vt| mem::read_ptr(vt, 0x50)) else { return Ok(None) };
    let index_of = fixed(GameFn(index_of), "the UI manager's index by hash")?;
    let index = caller.call(index_of, &[table, BOX_HASH])? as u32;
    let count = mem::read::<u32>(mgr, 0x8).unwrap_or(0);
    let index = if index < count { u64::from(index) } else { 0 };
    let Some(object) = mem::read_ptr(mgr, 0x10).and_then(|a| mem::read_ptr(a, index * 8)).filter(|&o| o != 0) else {
        return Ok(None);
    };
    let Some(cast) = mem::read_ptr(object, 0).and_then(|vt| mem::read_ptr(vt, 0x10)) else { return Ok(None) };
    let cast = fixed(GameFn(cast), "a layout's cast")?;
    let o = caller.call(cast, &[object, ty])?;
    Ok((o != 0).then_some(o))
}

/// Whether the layout's bytes say a box is up: opening or shown with no close asked for, or an open asked for and
/// not yet taken.
fn up(layout: u64) -> bool {
    let state = mem::read::<u8>(layout, STATE).unwrap_or(0);
    let request = mem::read::<i8>(layout, REQUEST).unwrap_or(0);
    (matches!(state, 1 | 2) && request >= 0) || (state == 0 && request > 0)
}

/// Whether this build has the close's functions (the fake game has its own box).
#[must_use]
pub fn available() -> bool {
    #[cfg(feature = "fake")]
    if FAKE_BOX.get().is_some() {
        return true;
    }
    CLOSE.exists()
}

#[cfg(feature = "fake")]
thread_local! {
    /// The fake game's box: whether it is up, `None` until the fake game makes one ([`fake_box`]).
    static FAKE_BOX: std::cell::Cell<Option<bool>> = const { std::cell::Cell::new(None) };
}

/// The fake game has a message box (`Some(up)`) or no box layout at all (`None`).
#[cfg(feature = "fake")]
pub fn fake_box(up: Option<bool>) {
    FAKE_BOX.set(up);
}

/// Whether a message box is up now: false when the UI has no box layout.
pub fn shown(caller: &mut impl Caller) -> Result<bool, GameCallError> {
    #[cfg(feature = "fake")]
    if let Some(up) = FAKE_BOX.get() {
        return Ok(up);
    }
    Ok(find(caller)?.is_some_and(up))
}

/// Closes the message box as the flows' close step does, played or at once: false when no box is up (nothing is
/// called then).
pub fn close(caller: &mut impl Caller, instant: bool) -> Result<bool, GameCallError> {
    #[cfg(feature = "fake")]
    if let Some(up) = FAKE_BOX.get() {
        FAKE_BOX.set(Some(false));
        return Ok(up);
    }
    let f = fixed(CLOSE, "the message box's close")?;
    let found = find(caller)?;
    if !found.is_some_and(up) {
        return Ok(false);
    }
    let Some(messages) = mem::read_ptr(MESSAGES, 0).and_then(|h| mem::read_ptr(h, 0)) else { return Ok(false) };
    caller.call(f, &[messages, u64::from(instant)])?;
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::call::CallResult;
    use host_sys::fake;

    const LAYOUT: u64 = 0x9000_0000;
    const SYSTEM: u64 = LAYOUT + 0xb00;
    /// The UI manager's index by hash, a layout's cast, and the type's guard byte and type (fake addresses).
    const INDEX_OF: u64 = 0x9100_0000;
    const CAST: u64 = 0x9100_0100;
    const TYPE: u64 = 0x9100_0200;
    const GUARD: u64 = 0x9100_0300;

    /// A UI manager holding a message box layout at index 2 of 3, its type's init done, and the message system.
    fn ui(state: u8, request: i8) {
        fake::reset();
        // (the UI manager's and the message system's holders share a page; the type's another)
        assert_eq!(UI_MANAGER & !0xfff, MESSAGES & !0xfff);
        assert_eq!(BOX_TYPE & !0xfff, BOX_TYPE_GUARD & !0xfff);
        fake::map(UI_MANAGER & !0xfff, 0x1000);
        fake::map(BOX_TYPE & !0xfff, 0x1000);
        fake::map(LAYOUT, 0x1000);
        fake::map(INDEX_OF, 0x1000);
        let (holder, mgr, sys_holder) = (LAYOUT + 0x800, LAYOUT + 0x900, LAYOUT + 0xa00);
        let (table, table_vt, array, layout_vt) = (LAYOUT + 0xc00, LAYOUT + 0xc80, LAYOUT + 0xd00, LAYOUT + 0xe00);
        fake::write_u64(UI_MANAGER, holder);
        fake::write_u64(holder, mgr);
        fake::write_u64(mgr + 0x48, table);
        fake::write_u64(table, table_vt);
        fake::write_u64(table_vt + 0x50, INDEX_OF);
        fake::write(mgr + 0x8, &3u32.to_le_bytes());
        fake::write_u64(mgr + 0x10, array);
        fake::write_u64(array + 2 * 8, LAYOUT);
        fake::write_u64(LAYOUT, layout_vt);
        fake::write_u64(layout_vt + 0x10, CAST);
        fake::write_u64(BOX_TYPE, TYPE);
        fake::write_u64(BOX_TYPE_GUARD, GUARD);
        fake::write(GUARD, &[1]);
        fake::write_u64(MESSAGES, sys_holder);
        fake::write_u64(sys_holder, SYSTEM);
        fake::write(LAYOUT + STATE, &[state]);
        fake::write(LAYOUT + REQUEST, &[request as u8]);
        fake::add_function(INDEX_OF, move |a| {
            assert_eq!(a[..2], [table, BOX_HASH]);
            CallResult { x0: 2, ..CallResult::default() }
        });
        fake::add_function(CAST, |a| {
            assert_eq!(a[..2], [LAYOUT, TYPE]);
            CallResult { x0: LAYOUT, ..CallResult::default() }
        });
    }

    #[test]
    fn a_box_up_is_closed_through_the_steps_close() {
        let asked = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        // (shown, opening, and an open asked for: each is up)
        for (state, request, instant) in [(2, 0, false), (1, 0, true), (0, 1, false)] {
            ui(state, request);
            let a = asked.clone();
            fake::add_function(CLOSE.0, move |x| {
                a.borrow_mut().push(x[..2].to_vec());
                CallResult::default()
            });
            assert_eq!(shown(&mut g), Ok(true));
            assert_eq!(close(&mut g, instant), Ok(true));
        }
        assert_eq!(*asked.borrow(), [vec![SYSTEM, 0], vec![SYSTEM, 1], vec![SYSTEM, 0]]);
    }

    #[test]
    fn no_box_up_is_nothing_to_close() {
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        // (not shown, closing, a close asked for and not yet taken)
        for (state, request) in [(0, 0), (3, 0), (0, -1), (2, -1)] {
            ui(state, request);
            fake::add_function(CLOSE.0, |_| panic!("no close without a box up"));
            assert_eq!(shown(&mut g), Ok(false));
            assert_eq!(close(&mut g, false), Ok(false));
        }
        // (the layout is not a box: its cast answers 0)
        ui(2, 0);
        fake::add_function(CAST, |_| CallResult::default());
        fake::add_function(CLOSE.0, |_| panic!("no close without a layout"));
        assert_eq!(close(&mut g, false), Ok(false));
        // (the box type's init has not run: no box made yet, nothing called)
        ui(2, 0);
        fake::write(GUARD, &[0]);
        fake::add_function(INDEX_OF, |_| panic!("no lookup before the type's init"));
        assert_eq!(shown(&mut g), Ok(false));
    }
}
