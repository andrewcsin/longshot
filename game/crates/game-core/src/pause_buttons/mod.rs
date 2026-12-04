//! Buttons of the mods' on the pause menu's System page, below Title Screen (`game.pauseMenu`).
//!
//! The page makes five buttons from its layout's panes. [`layout`] gives the layout two more panes as the game reads
//! it, and the sites here make a button on each that is taken, as the page makes its own:
//! - `pauseButtons.layout`: the layout's bytes about to be read: the edited copy in their place.
//! - `pauseButtons.screen`: the pause screen being set up (kept, to know when it goes).
//! - `pauseButtons.page`: the System page's own buttons made: ours after them, with their texts.
//! - `pauseButtons.state`: a button's state about to change: ours' controls are noted, to know when the cursor is on
//!   one.
//!
//! A press: the game never sees the A that chooses one of ours. A choice the game makes leaves the page waiting for its
//! script's end of it, which a button it does not know has none of: the menu could then not be left. So while the
//! cursor is on one and the game is paused, the host keeps A from the game and counts its presses ([`frame`]).
//! - `pauseButtons.gone`: the screen destroyed: its buttons forgotten.
//!
//! The page is made when the game makes its pause screen, so a button added or removed shows from the next time it
//! does.

pub mod layout;

use std::sync::{Mutex, PoisonError};

use game_sites::SiteCx;
use guest::GameFn;

use crate::call::{self, Caller, GameCallError};
use crate::mem;

pub use layout::SLOTS;

/// The longest label a button shows, in bytes of UTF-8.
pub const LABEL_MAX: usize = 48;

// ---- the game's functions (build e0f3ccfa) ----

/// A layout's part by its name (page, name).
const PART: GameFn = GameFn(0x8045_c3e0);
/// The game's allocation (size, heap, alignment).
const ALLOC: GameFn = GameFn(0x8005_ebe0);
/// A button object's constructor (button, part).
const BUTTON_NEW: GameFn = GameFn(0x80f9_9390);
/// ... and its set-up (button, heap).
const BUTTON_INIT: GameFn = GameFn(0x8045_c6c0);
/// A part's layout (part + 0x40).
const PART_LAYOUT: GameFn = GameFn(0x8045_c040);
/// A layout's pane by index.
const LAYOUT_PANE: GameFn = GameFn(0x8045_b1f0);
/// A text box given a message (pane, {text, length, -1}, 0).
const SET_TEXT: GameFn = GameFn(0x8045_9520);

const BUTTON_SIZE: u64 = 0x68;
/// The System page's layout part, in its object.
const PAGE_PART: u64 = 0x20;
/// A part's own layout, in the part.
const PART_BODY: u64 = 0x40;
/// A layout's pane count (16 bits).
const LAYOUT_COUNT: u64 = 0x13c;
/// A pane's flags: bit 0 visible, its type at bits 22-25, 2 a text box.
const PANE_FLAGS: u64 = 0xa8;
const TEXT_BOX: u32 = 2;
const VISIBLE: u32 = 1;
/// More than the two slots add to the layout.
const COPY_ROOM: usize = 0x2000;
/// A button control's part.
const CONTROL_PART: u64 = 0x20;
/// The sites the buttons work through: all of them, or none of the buttons (a button drawn that cannot be told from
/// the game's own would lock the menu).
const SITES: [&str; 5] =
    ["pauseButtons.layout", "pauseButtons.screen", "pauseButtons.page", "pauseButtons.state", "pauseButtons.gone"];

/// Whether this game build places every one of the buttons' sites.
#[must_use]
pub fn available() -> bool {
    SITES.iter().all(|s| game_sites::placed(s))
}

/// A button control's state (its part is above), and the states of one the cursor is on.
const CONTROL_STATE: u64 = 0x38;
const CURSOR_ON: [u8; 2] = [1, 3];
/// Our guest memory, a slot each: the pane's name, the label, and the record the text setter takes.
const NAME_AT: u64 = 0;
const TEXT_AT: u64 = 0x20;
const RECORD_AT: u64 = 0x60;
const SLOT_BYTES: u64 = 0x80;

#[derive(Debug, Clone, PartialEq, Eq)]
struct Button {
    key: u64,
    label: String,
}

#[derive(Debug, Default, Clone, Copy)]
struct Page {
    screen: u64,
    /// Each slot's part and the button whose it is (0, none).
    parts: [u64; SLOTS],
    keys: [u64; SLOTS],
    /// Each slot's button control, as last seen changing its state.
    controls: [u64; SLOTS],
}

#[derive(Debug, Default)]
struct State {
    buttons: [Option<Button>; SLOTS],
    page: Page,
    /// The button the cursor was last on, and the host's count of presses at the last frame.
    on: u64,
    counted: u32,
    /// Our guest memory, 0 until taken.
    memory: u64,
    /// Each layout edited: the hash of the bytes it was made from (its pointers as offsets), and our copy (0, not the
    /// layout known).
    layouts: Vec<(u64, u64)>,
}

static STATE: Mutex<State> = Mutex::new(State {
    buttons: [None, None],
    page: Page { screen: 0, parts: [0; SLOTS], keys: [0; SLOTS], controls: [0; SLOTS] },
    on: 0,
    counted: 0,
    memory: 0,
    layouts: Vec::new(),
});

/// The lock, never held across a call into the game ([`crate::call`]).
fn state() -> std::sync::MutexGuard<'static, State> {
    STATE.lock().unwrap_or_else(PoisonError::into_inner)
}

/// Puts a button of `key` (not 0) in the first free slot: false when every slot is taken.
#[must_use]
pub fn add(key: u64, label: &str) -> bool {
    let mut s = state();
    let Some(free) = s.buttons.iter_mut().find(|b| b.is_none()) else { return false };
    let mut end = label.len().min(LABEL_MAX);
    while !label.is_char_boundary(end) {
        end -= 1;
    }
    *free = Some(Button { key, label: label[..end].to_owned() });
    true
}

/// Takes `key`'s button out. A press of it not yet taken is dropped.
pub fn remove(key: u64) {
    let mut s = state();
    for b in &mut s.buttons {
        if b.as_ref().is_some_and(|b| b.key == key) {
            *b = None;
        }
    }
}

/// A game frame's: the host told whether the cursor is on one of the buttons (`paused`: the game is, so its menu may
/// be up), and the keys of the buttons pressed since the last frame.
#[must_use]
pub fn frame(paused: bool) -> Vec<u64> {
    let count = host_sys::input::pad_menu_presses();
    let mut s = state();
    let mut pressed = Vec::new();
    // (the presses are of the button the cursor was on when they were made: the last frame's)
    if count != s.counted {
        s.counted = count;
        let on = s.on;
        if on != 0 && s.buttons.iter().flatten().any(|b| b.key == on) {
            pressed.push(on);
        }
    }
    let page = s.page;
    let slot = (0..SLOTS).find(|&i| {
        paused
            && page.controls[i] != 0
            && mem::read::<u8>(page.controls[i], CONTROL_STATE).is_some_and(|v| CURSOR_ON.contains(&v))
    });
    // (a button taken away keeps its A from the game while the page still shows it: choosing it would lock the page)
    s.on = slot.map_or(0, |i| page.keys[i]);
    drop(s);
    host_sys::input::pad_menu_button(slot.is_some());
    pressed
}

/// The edited copy of the layout at `at`, or 0 when it is not the layout known. The copies are kept by what the layout
/// holds: another loaded where an earlier one was gets its own, and the same one again the copy made before.
fn edited(at: u64) -> u64 {
    let mut head = [0u8; 12];
    if !mem::read_bytes(at, 0, &mut head) {
        return 0;
    }
    let Some(size) = layout::size_of(&head).filter(|&n| n <= 0x10_0000) else { return 0 };
    let mut old = vec![0u8; size];
    if !mem::read_bytes(at, 0, &mut old) {
        return 0;
    }
    // (loaded, its pointers are addresses: as offsets, the same wherever it is)
    let mut offsets = old.clone();
    layout::rebase(&mut offsets, at, 0);
    let hash = {
        let mut h = std::collections::hash_map::DefaultHasher::new();
        std::hash::Hash::hash(&offsets, &mut h);
        std::hash::Hasher::finish(&h)
    };
    let known = state().layouts.iter().find(|l| l.0 == hash).map(|l| l.1);
    if let Some(copy) = known {
        return copy;
    }
    // (checked before any memory is taken, which is never given back; the copy's pointers are to the copy's own)
    let copy = layout::add_slots(&offsets, 0)
        .filter(|new| new.len() <= size + COPY_ROOM)
        .and_then(|_| {
            let to = host_sys::mem::sys_alloc((size + COPY_ROOM) as u64, 0x100)?;
            layout::rebase(&mut old, at, to);
            let new = layout::add_slots(&old, to)?;
            mem::write_bytes(to, 0, &new).then_some(to)
        })
        .unwrap_or(0);
    if copy == 0 {
        host_sys::log::warn(
            "pause menu: its System page's layout is not the one known: the mods' buttons are not shown",
        );
    }
    state().layouts.push((hash, copy));
    copy
}

fn call1(c: &mut impl Caller, f: GameFn, what: &'static str, args: &[u64]) -> Result<u64, GameCallError> {
    let f = call::fixed(f, what)?;
    Ok(c.call(f, args)?)
}

/// Our memory for the slots, with the panes' names in it.
fn memory() -> Option<u64> {
    let kept = state().memory;
    if kept != 0 {
        return Some(kept);
    }
    let m = host_sys::mem::sys_alloc(SLOT_BYTES * SLOTS as u64, 16)?;
    for (slot, name) in layout::NAMES.iter().enumerate() {
        mem::write_bytes(m + SLOT_BYTES * slot as u64, NAME_AT, name.as_bytes()).then_some(())?;
    }
    state().memory = m;
    Some(m)
}

/// The label given to each text box of the part (the text and its shadow).
fn set_label(c: &mut impl Caller, part: u64, at: u64, label: &str) -> Result<(), GameCallError> {
    let mut text = [0u8; LABEL_MAX + 1];
    text[..label.len()].copy_from_slice(label.as_bytes());
    let record = at + RECORD_AT;
    if !(mem::write_bytes(at, TEXT_AT, &text)
        && mem::write::<u64>(record, 0, at + TEXT_AT)
        && mem::write::<u32>(record, 8, label.len() as u32)
        && mem::write::<u64>(record, 16, u64::MAX))
    {
        return Ok(());
    }
    let tree = call1(c, PART_LAYOUT, "a part's layout", &[part + PART_BODY])?;
    if tree == 0 {
        return Ok(());
    }
    let panes = mem::read::<u16>(tree, LAYOUT_COUNT).unwrap_or(0).min(64);
    for i in 0..panes {
        let pane = call1(c, LAYOUT_PANE, "a layout's pane", &[tree, u64::from(i)])?;
        if pane != 0 && mem::read::<u32>(pane, PANE_FLAGS).is_some_and(|f| (f >> 22) & 0xf == TEXT_BOX) {
            call1(c, SET_TEXT, "a text box's text", &[pane, record, 0])?;
        }
    }
    Ok(())
}

/// Shows each taken slot of the page and makes its button. A slot with none stays as the layout has it: hidden.
fn make(c: &mut impl Caller, system: u64, heap: u64) -> Result<(), GameCallError> {
    if !available() {
        return Ok(());
    }
    let page = mem::read_ptr(system, PAGE_PART).unwrap_or(0);
    let Some(ours) = memory().filter(|_| page != 0) else { return Ok(()) };
    let buttons = state().buttons.clone();
    for (slot, button) in buttons.iter().enumerate() {
        let at = ours + SLOT_BYTES * slot as u64;
        let part = call1(c, PART, "a layout's part", &[page, at + NAME_AT])?;
        if part == 0 {
            // (the layout was not edited)
            return Ok(());
        }
        let Some(button) = button else { continue };
        let tree = call1(c, PART_LAYOUT, "a part's layout", &[page + PART_BODY])?;
        let pane = call1(c, LAYOUT_PANE, "a layout's pane", &[tree, (layout::FIRST_PANE + slot) as u64])?;
        // (written as the page is made, before it is first laid out and drawn: its panes are all to be worked out yet)
        let Some(flags) = mem::read::<u32>(pane, PANE_FLAGS).filter(|_| pane != 0) else { return Ok(()) };
        let _ = mem::write::<u32>(pane, PANE_FLAGS, flags | VISIBLE);
        let object = call1(c, ALLOC, "the game's allocation", &[BUTTON_SIZE, heap, 8])?;
        if object == 0 {
            return Ok(());
        }
        call1(c, BUTTON_NEW, "a button's constructor", &[object, part])?;
        // (noted before the button is set up, so that its control is known as ours whatever fails after)
        {
            let mut s = state();
            s.page.parts[slot] = part;
            s.page.keys[slot] = button.key;
        }
        call1(c, BUTTON_INIT, "a button's set-up", &[object, heap])?;
        set_label(c, part, at, &button.label)?;
    }
    Ok(())
}

// ---- the sites ----

/// `pauseButtons.layout`: a layout's bytes (x0) and its name (x25), about to be read.
pub(crate) fn on_layout(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let (data, name) = (g.x(0), g.x(25));
    let mut b = [0u8; 16];
    if data != 0 && mem::read_bytes(name, 0, &mut b) && &b == b"PaSystemMenu_00\0" {
        let copy = edited(data);
        if copy != 0 {
            g.set_x(0, copy);
        }
    }
    0
}

/// `pauseButtons.screen` (entry): the pause screen (x0) being set up.
pub(crate) fn on_screen(cx: &mut SiteCx<'_, '_>) -> i32 {
    let screen = cx.guest().x(0);
    state().page = Page { screen, ..Page::default() };
    0
}

/// `pauseButtons.page`: the System page (x20) has made its own buttons, from the heap x19.
pub(crate) fn on_page(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let (system, heap) = (g.x(20), g.x(19));
    if let Err(e) = make(g, system, heap) {
        host_sys::log::warn(&format!("pause menu: the mods' buttons were not made: {e}"));
    }
    0
}

/// `pauseButtons.state` (entry): a button control (x0) about to change its state: ours noted.
pub(crate) fn on_state(cx: &mut SiteCx<'_, '_>) -> i32 {
    let control = cx.guest().x(0);
    let new = cx.guest().x(1) as u8;
    if let Some(key) = note(control, mem::read_ptr(control, CONTROL_PART).unwrap_or(0)) {
        // (the host told at once, not at the next frame: A may come in this one. A page's cursor moves while it is up)
        let on = CURSOR_ON.contains(&new);
        if on {
            state().on = key;
        }
        host_sys::input::pad_menu_button(on);
    }
    0
}

/// `control` is the button control of the part `part`: kept when the part is one of our slots', which is its key.
fn note(control: u64, part: u64) -> Option<u64> {
    let mut s = state();
    let slot = s.page.parts.iter().position(|&p| p != 0 && p == part)?;
    s.page.controls[slot] = control;
    Some(s.page.keys[slot])
}

/// `pauseButtons.gone` (entry): a screen (x0) being destroyed.
pub(crate) fn on_gone(cx: &mut SiteCx<'_, '_>) -> i32 {
    let screen = cx.guest().x(0);
    let mut s = state();
    if screen != 0 && screen == s.page.screen {
        s.page = Page::default();
    }
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The tests share the module's one state.
    static ONE: Mutex<()> = Mutex::new(());

    #[test]
    fn a_press_while_the_cursor_is_on_a_button_reaches_it() {
        let _one = ONE.lock().unwrap_or_else(PoisonError::into_inner);
        host_sys::fake::reset();
        host_sys::fake::map(0x80_0000, 0x100);
        assert!(add(5, "Five"));
        state().page = Page { screen: 7, parts: [0x10, 0], keys: [5, 0], controls: [0; SLOTS] };
        assert_eq!(note(0x80_0000, 0x10), Some(5));
        host_sys::fake::write(0x80_0000 + CONTROL_STATE, &[3]);
        assert!(!host_sys::fake::press_menu_button(), "not before the cursor is known to be on it");
        assert!(frame(true).is_empty());
        assert!(host_sys::fake::press_menu_button());
        assert_eq!(frame(true), [5]);
        assert!(frame(true).is_empty(), "once");
        assert!(frame(false).is_empty());
        assert!(!host_sys::fake::press_menu_button(), "not while the game runs");
        remove(5);
        state().page = Page::default();
    }

    #[test]
    fn two_slots_and_their_controls() {
        let _one = ONE.lock().unwrap_or_else(PoisonError::into_inner);
        assert!(add(1, "One"));
        assert!(add(2, &"é".repeat(40)));
        assert!(!add(3, "Three"), "both slots taken");
        assert_eq!(state().buttons[1].as_ref().unwrap().label.len(), LABEL_MAX, "cut at a whole letter");
        state().page = Page { screen: 7, parts: [0x10, 0x20], keys: [1, 2], controls: [0; SLOTS] };
        note(0x100, 0);
        note(0x200, 0x30);
        assert_eq!(state().page.controls, [0, 0], "no part, and the game's own button");
        note(0x300, 0x20);
        assert_eq!(state().page.controls, [0, 0x300]);
        remove(1);
        remove(2);
        assert!(add(3, "Three"), "a slot freed");
        remove(3);
        state().page = Page::default();
    }
}
