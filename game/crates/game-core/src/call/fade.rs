//! The game's screen fade: the UI layout its flows' `EventEventFadeOut` / `EventEventFadeIn` steps play.
//!
//! The fade is a layout object in the UI manager (the location `fade.uiManager`), looked up by its hash
//! (`fade.uiLookup`). A fade sets its colour and speed (`fade.set`: the layout's "Color" animation frame and a speed
//! preset), then opens the layout (the screen goes to the colour) or closes it (the screen comes back), as the flows'
//! nodes do; the hash, the vtable's slots and the state byte are in `crate::layout::fade`.

use guest::GameFn;

use super::{Caller, GameCallError, func};
use crate::layout::fade as layout;
use crate::locations::Location;
use crate::mem;

/// The fade layout, `None` when the UI has none now.
pub fn find(caller: &mut impl Caller) -> Result<Option<u64>, GameCallError> {
    let f = func(Location::fade_uiLookup)?;
    let holder = Location::fade_uiManager.addr();
    let Some(mgr) = mem::read_ptr(holder, 0).and_then(|h| mem::read_ptr(h, 0)) else { return Ok(None) };
    let o = caller.call(f, &[mgr, layout::FADE_HASH])?;
    Ok((o != 0).then_some(o))
}

/// Sets the next open's or close's colour and speed preset.
pub fn set(caller: &mut impl Caller, fade: u64, color: u32, length: u32) -> Result<(), GameCallError> {
    let f = func(Location::fade_set)?;
    caller.call(f, &[fade, u64::from(color), u64::from(length), 0, 0])?;
    Ok(())
}

/// Calls the layout's vtable entry at `slot` with `mode`.
fn virtual_call(caller: &mut impl Caller, fade: u64, slot: u64, mode: i32) -> Result<(), GameCallError> {
    let f = mem::read_ptr(fade, 0)
        .and_then(|vt| mem::read_ptr(vt, slot))
        .map(GameFn)
        .ok_or(GameCallError::NotInBuild("the fade layout's vtable"))?;
    caller.call(f, &[fade, mode as u32 as u64])?;
    Ok(())
}

/// Opens the fade: the screen goes to its colour (`mode` 1 played, 3 at once).
pub fn open(caller: &mut impl Caller, fade: u64, mode: i32) -> Result<(), GameCallError> {
    virtual_call(caller, fade, layout::VT_OPEN, mode)
}

/// Closes the fade: the screen comes back (`mode` -1 played, -4 at once).
pub fn close(caller: &mut impl Caller, fade: u64, mode: i32) -> Result<(), GameCallError> {
    virtual_call(caller, fade, layout::VT_CLOSE, mode)
}

/// Where the fade is: what its state byte says.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum State {
    /// Not shown: the screen is clear.
    Clear,
    /// Opening: the screen is going to the colour.
    FadingOut,
    /// Shown: the screen is the colour.
    Out,
    /// Closing: the screen is coming back.
    FadingIn,
}

impl State {
    fn of(byte: u8) -> Option<Self> {
        Some(match byte {
            0 => Self::Clear,
            1 => Self::FadingOut,
            2 => Self::Out,
            3 => Self::FadingIn,
            _ => return None,
        })
    }
}

/// A fade asked for: out (to the colour) or in (back), its colour (0 black, 1 white in the game's flows) and speed
/// preset (0 to 4; the flows use 0, 1 and 3; 1 is about a second), and whether it is played or at once.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Fade {
    /// To the colour (true) or back (false).
    pub out: bool,
    /// The colour preset and the speed preset to set first; `None` sets nothing, so the fade keeps the colour and
    /// speed it has (what the last fade, the game's or a mod's, set).
    pub look: Option<(u32, u32)>,
    /// At once instead of played.
    pub instant: bool,
}

/// The speed presets the game has.
pub const SPEEDS: u32 = 5;

/// Whether this build has the fade's functions (the fake game has its own).
#[must_use]
pub fn available() -> bool {
    #[cfg(feature = "fake")]
    if FAKE_STATE.get().is_some() {
        return true;
    }
    Location::fade_uiLookup.func().is_some() && Location::fade_set.func().is_some()
}

#[cfg(feature = "fake")]
thread_local! {
    /// The fake game's fade: its state byte, `None` until the fake game makes it ([`fake_layout`]).
    static FAKE_STATE: std::cell::Cell<Option<u8>> = const { std::cell::Cell::new(None) };
    /// The fake game's fade's colour: the last set.
    static FAKE_COLOR: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
}

/// The fake game's fade now: its state and colour (0 black, 1 white: the last fade's that set one); `None` with no
/// fade layout.
#[cfg(feature = "fake")]
#[must_use]
pub fn fake_now() -> Option<(State, u32)> {
    FAKE_STATE.get().and_then(State::of).map(|s| (s, FAKE_COLOR.get()))
}

/// The fake game has a fade layout (clear) or none.
#[cfg(feature = "fake")]
pub fn fake_layout(present: bool) {
    FAKE_STATE.set(present.then_some(0));
    FAKE_COLOR.set(0);
}

/// The fade's state now, `None` when the UI has no fade layout (before the title's UI is made).
pub fn state(caller: &mut impl Caller) -> Result<Option<State>, GameCallError> {
    #[cfg(feature = "fake")]
    if let Some(b) = FAKE_STATE.get() {
        return Ok(State::of(b));
    }
    let Some(o) = find(caller)? else { return Ok(None) };
    Ok(layout::STATE.read(o).and_then(State::of))
}

/// Plays a fade as the flows' fade steps do: false when the UI has no fade layout now. The fake game's fade takes
/// it at once (played or not).
pub fn fade(caller: &mut impl Caller, f: Fade) -> Result<bool, GameCallError> {
    #[cfg(feature = "fake")]
    if FAKE_STATE.get().is_some() {
        FAKE_STATE.set(Some(if f.out { 2 } else { 0 }));
        if let Some((color, _)) = f.look {
            FAKE_COLOR.set(color);
        }
        return Ok(true);
    }
    let Some(o) = find(caller)? else { return Ok(false) };
    if let Some((color, speed)) = f.look {
        set(caller, o, color, speed.min(SPEEDS - 1))?;
    }
    match (f.out, f.instant) {
        (true, false) => open(caller, o, 1)?,
        (true, true) => open(caller, o, 3)?,
        (false, false) => close(caller, o, -1)?,
        (false, true) => close(caller, o, -4)?,
    }
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::call::CallResult;
    use host_sys::fake;

    use crate::locations::fake as locations;

    const LAYOUT: u64 = 0x9000_0000;
    const UI_MANAGER: u64 = 0x84c9_e098;
    const LOOKUP: u64 = 0x826c_af30;
    const SET: u64 = 0x833f_b780;

    /// A UI manager holding a fade layout whose vtable's open and close are fake functions.
    fn ui() {
        fake::reset();
        locations::reset();
        locations::set(Location::fade_uiManager, UI_MANAGER);
        locations::set(Location::fade_uiLookup, LOOKUP);
        locations::set(Location::fade_set, SET);
        fake::map(UI_MANAGER & !0xfff, 0x1000);
        fake::map(LAYOUT, 0x1000);
        let (holder, mgr, vt) = (LAYOUT + 0x800, LAYOUT + 0x900, LAYOUT + 0xa00);
        fake::write_u64(UI_MANAGER, holder);
        fake::write_u64(holder, mgr);
        fake::write_u64(LAYOUT, vt);
        fake::write_u64(vt + layout::VT_OPEN, 0x9100_0000);
        fake::write_u64(vt + layout::VT_CLOSE, 0x9100_0100);
        fake::add_function(LOOKUP, move |a| {
            assert_eq!(a[..2], [mgr, layout::FADE_HASH]);
            CallResult { x0: LAYOUT, ..CallResult::default() }
        });
    }

    #[test]
    fn a_fade_sets_its_colour_and_speed_then_opens_or_closes_the_layout() {
        ui();
        let asked = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
        for (f, what) in [(SET, "set"), (0x9100_0000, "open"), (0x9100_0100, "close")] {
            let asked = asked.clone();
            fake::add_function(f, move |a| {
                asked.borrow_mut().push((what, a.to_vec()));
                CallResult::default()
            });
        }
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        let out = Fade { out: true, look: Some((1, 9)), instant: false };
        assert_eq!(fade(&mut g, out), Ok(true));
        assert_eq!(fade(&mut g, Fade { out: false, look: Some((0, 1)), instant: true }), Ok(true));
        // (no look: nothing set, the fade keeps its white; closed played)
        assert_eq!(fade(&mut g, Fade { out: false, look: None, instant: false }), Ok(true));
        let a = asked.borrow();
        // (the speed held to the presets; open 1 played, close -4 at once)
        assert_eq!(a[0], ("set", vec![LAYOUT, 1, 4, 0, 0]));
        assert_eq!(a[1], ("open", vec![LAYOUT, 1]));
        assert_eq!(a[3], ("close", vec![LAYOUT, u64::from(-4i32 as u32)]));
        assert_eq!(a[4], ("close", vec![LAYOUT, u64::from(-1i32 as u32)]));
        assert_eq!(a.len(), 5);
        fake::write(LAYOUT + layout::STATE.offset(), &[2]);
        assert_eq!(state(&mut g), Ok(Some(State::Out)));
    }

    #[test]
    fn no_layout_is_no_fade() {
        ui();
        fake::add_function(LOOKUP, |_| CallResult::default());
        fake::add_function(SET, |_| panic!("no set without a layout"));
        let mut raw = guest::Ctx::zeroed();
        let mut g = guest::GuestCtx::new(&mut raw);
        assert_eq!(fade(&mut g, Fade { out: true, look: Some((0, 1)), instant: false }), Ok(false));
        assert_eq!(state(&mut g), Ok(None));
    }
}
