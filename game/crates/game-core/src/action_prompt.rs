//! A command shown on the action ring for a mod (`longshot/ui`'s `showActionPrompt`): what the ring's screen reads
//! while a mod holds one, in place of the game's own.
//!
//! The ring (`UIDoCommandScreen`) shows what the game's behaviour nodes put in a game data struct, rewritten by the
//! player's own logic every frame, so a flag written from outside lasts until the game's next write. Two sites in the
//! screen's update ([`crate::layout::action_prompt`]) are where a held prompt goes instead: `ring.button`, right
//! after the update read the button, puts the held one in the screen; `ring.command`, right after it read the
//! command's name, points the read at the held name (a String64-sized buffer of guest memory, from the system region)
//! and says the member was found. The rest of the update is the game's: the button's place on the ring (the controls'),
//! its icon, its label's text from `LayoutMsg/DoCommand_00.msbt` and its animation.
//!
//! One prompt shows at a time, the last one asked for; [`clear`] gives the ring back to the game. The state is atomics:
//! the screen's update runs on a job thread, the API on the main one.

use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};

use game_sites::{SiteCx, SiteFn};
use guest::GuestCtx;

use crate::layout::action_prompt as layout;
use crate::mem;

/// The held button's hash, 0 none.
static BUTTON: AtomicU32 = AtomicU32::new(0);
/// The guest address of the held command's name (a NUL-ended text), 0 none: read with [`BUTTON`].
static COMMAND: AtomicU64 = AtomicU64::new(0);
/// The ring is to read its flags again at its next update: a prompt shown or given back (the game's own flags have
/// not changed, so the ring would keep what it drew).
static REAPPLY: AtomicBool = AtomicBool::new(false);
/// The two name buffers (guest memory, never freed), made at the first prompt: a new name goes in the one the screen
/// is not pointed at, so a read in flight sees a whole name.
static BUFFERS: Mutex<Option<[u64; 2]>> = Mutex::new(None);

/// Why a prompt was not shown.
#[derive(Debug, Clone, Copy, PartialEq, Eq, thiserror::Error)]
pub enum PromptError {
    /// Not one of the ring's buttons ([`layout::BUTTONS`]).
    #[error("not one of the action ring's buttons (A, B, X, Y)")]
    Button,
    /// A name of no bytes, longer than the game keeps, or with a NUL in it.
    #[error("a command's name is 1 to 63 bytes, with no NUL")]
    Command,
    /// No guest memory for the name.
    #[error("no guest memory for the command's name")]
    NoMemory,
}

/// The hash of a Switch button's value in the ring's button enum, `None` for one the ring has no place for.
#[must_use]
pub fn button_hash(button: &str) -> Option<u32> {
    layout::BUTTONS.iter().find(|(name, _)| *name == button).map(|&(_, h)| h)
}

/// The ring shows `command` (a label of `LayoutMsg/DoCommand_00.msbt`: the caller checks it is one) on the Switch
/// button `button`, in place of what the game asks, until [`clear`] or the next `show`.
pub fn show(button: &str, command: &str) -> Result<(), PromptError> {
    let button = button_hash(button).ok_or(PromptError::Button)?;
    if command.is_empty() || command.len() > layout::COMMAND_MAX || command.contains('\0') {
        return Err(PromptError::Command);
    }
    let mut text = [0u8; layout::COMMAND_MAX + 1];
    text[..command.len()].copy_from_slice(command.as_bytes());
    let mut buffers = BUFFERS.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    // (made at the first prompt; made again when they can no longer be written: a fake game's memory begun anew)
    let mut to = 0;
    for _ in 0..2 {
        if buffers.is_none() {
            let size = layout::COMMAND_MAX as u64 + 1;
            let a = host_sys::mem::sys_alloc(size, 16).ok_or(PromptError::NoMemory)?;
            let b = host_sys::mem::sys_alloc(size, 16).ok_or(PromptError::NoMemory)?;
            *buffers = Some([a, b]);
        }
        let [a, b] = buffers.unwrap_or([0, 0]);
        let next = if COMMAND.load(Ordering::Acquire) == a { b } else { a };
        if mem::write_bytes(next, 0, &text) {
            to = next;
            break;
        }
        *buffers = None;
    }
    if to == 0 {
        return Err(PromptError::NoMemory);
    }
    // (the button first, then the name: a read that sees the new name sees its button)
    BUTTON.store(button, Ordering::Release);
    COMMAND.store(to, Ordering::Release);
    REAPPLY.store(true, Ordering::Release);
    Ok(())
}

/// The ring is the game's again.
pub fn clear() {
    let was = COMMAND.swap(0, Ordering::AcqRel) != 0;
    BUTTON.store(0, Ordering::Release);
    if was {
        REAPPLY.store(true, Ordering::Release);
    }
}

/// The prompt the ring shows for a mod now: (its Switch button, its command), `None` when none is held (the fake
/// game's `actionPrompt`, for a mod's tests).
#[must_use]
pub fn shown() -> Option<(String, String)> {
    let (button, command) = held()?;
    let name = layout::BUTTONS.iter().find(|&&(_, h)| h == button)?.0;
    let mut text = [0u8; layout::COMMAND_MAX + 1];
    if !mem::read_bytes(command, 0, &mut text) {
        return None;
    }
    let end = text.iter().position(|&b| b == 0).unwrap_or(text.len());
    Some((name.to_owned(), String::from_utf8_lossy(&text[..end]).into_owned()))
}

/// The held prompt: (its button's hash, its name's guest address), `None` when none is held.
fn held() -> Option<(u32, u64)> {
    let command = COMMAND.load(Ordering::Acquire);
    let button = BUTTON.load(Ordering::Acquire);
    (command != 0 && button != 0).then_some((button, command))
}

/// `ring.update` (the ring's per-frame update's entry): while a prompt is held, and once after one is given back,
/// the screen asked to read its flags (and so the prompt, or the game's own again) at this update.
fn action_update(g: &mut GuestCtx<'_>) {
    let again = REAPPLY.swap(false, Ordering::AcqRel);
    if again || held().is_some() {
        let _ = layout::SCREEN_REAPPLY.write(g.x(layout::UPDATE_SCREEN_REG), 1);
    }
}

/// `ring.button` (before the test of the button read's answer): the held button in the screen, read.
fn action_button(g: &mut GuestCtx<'_>) {
    let Some((button, _)) = held() else { return };
    if layout::SCREEN_BUTTON.write(g.x(layout::SCREEN_REG), button) {
        g.set_w(layout::FOUND_REG, 1);
    }
}

/// `ring.command` (before the test of the command read's answer): the read pointed at the held name, found.
fn action_command(g: &mut GuestCtx<'_>) {
    let Some((_, command)) = held() else { return };
    if layout::COMMAND_SLOT.write(g.x(layout::FRAME_REG), command) {
        g.set_w(layout::FOUND_REG, 1);
    }
}

/// What the game's close node does with a prompt held: (the ring opened first, the close skipped). With none held,
/// the game's own close; with one, never closed, and opened when the game has it shut (its mode 0).
fn close_step(held: bool, mode_now: Option<u32>) -> (bool, bool) {
    if !held {
        return (false, false);
    }
    (mode_now == Some(0), true)
}

/// `ring.close` (in the game's close node, the ring's screen found): while a prompt is held the ring stays open, and a
/// shut ring is opened as the game's open node opens it (its In; its mode the close's, so the game's next close after
/// the prompt is given back shuts it again), to read the prompt at its next update. Non-zero skips the close.
fn ring_close(g: &mut GuestCtx<'_>) -> i32 {
    let screen = g.x(layout::CLOSE_SCREEN_REG);
    let mode = g.w(layout::CLOSE_MODE_REG);
    let (open, skip) = close_step(held().is_some(), layout::SCREEN_MODE.read(screen));
    if open && crate::call::ring::open(g, screen).is_ok() {
        let _ = layout::SCREEN_MODE.write(screen, mode);
    }
    if skip {
        let _ = layout::SCREEN_REAPPLY.write(screen, 1);
    }
    i32::from(skip)
}

fn on_ring_close(cx: &mut SiteCx<'_, '_>) -> i32 {
    ring_close(cx.guest())
}

fn on_action_update(cx: &mut SiteCx<'_, '_>) -> i32 {
    action_update(cx.guest());
    0
}

fn on_action_button(cx: &mut SiteCx<'_, '_>) -> i32 {
    action_button(cx.guest());
    0
}

fn on_action_command(cx: &mut SiteCx<'_, '_>) -> i32 {
    action_command(cx.guest());
    0
}

/// This module's engine callbacks, by site (for `engine::install`).
pub(crate) const ENGINE_CALLBACKS: &[(&str, SiteFn)] = &[
    ("ring.close", on_ring_close),
    ("ring.update", on_action_update),
    ("ring.button", on_action_button),
    ("ring.command", on_action_command),
];

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    /// The tests share the held prompt.
    static ONE: Mutex<()> = Mutex::new(());

    const SCREEN: u64 = 0x8000_0000;
    const FRAME: u64 = 0x8001_0000;

    /// The update at a site: x19 the screen, x29 its frame, w0 the read's answer (`found`).
    fn at_site(f: fn(&mut GuestCtx<'_>), found: u32) -> u32 {
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        g.set_x(layout::SCREEN_REG, SCREEN);
        g.set_x(layout::FRAME_REG, FRAME);
        g.set_w(layout::FOUND_REG, found);
        f(&mut g);
        g.w(layout::FOUND_REG)
    }

    fn fresh() -> std::sync::MutexGuard<'static, ()> {
        let one = ONE.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        fake::reset();
        fake::map(SCREEN, 0x1000);
        fake::map(FRAME, 0x1000);
        *BUFFERS.lock().unwrap() = None;
        clear();
        // (what the game read: the A button, and its own name's pointer)
        assert!(layout::SCREEN_BUTTON.write(SCREEN, button_hash("A").unwrap()));
        assert!(layout::COMMAND_SLOT.write(FRAME, 0x1234));
        one
    }

    fn name_at(addr: u64) -> String {
        let b = fake::read(addr, layout::COMMAND_MAX + 1);
        String::from_utf8(b.split(|&c| c == 0).next().unwrap().to_vec()).unwrap()
    }

    #[test]
    fn with_none_held_the_ring_reads_what_the_game_asked() {
        let _one = fresh();
        assert_eq!(at_site(action_button, 0), 0);
        assert_eq!(at_site(action_command, 0), 0);
        assert_eq!(layout::SCREEN_BUTTON.read(SCREEN), button_hash("A"));
        assert_eq!(layout::COMMAND_SLOT.read(FRAME), Some(0x1234));
    }

    #[test]
    fn a_held_prompt_is_what_the_ring_reads_until_it_is_cleared() {
        let _one = fresh();
        show("Y", "FatalBlow").unwrap();
        assert_eq!(at_site(action_button, 0), 1, "the button found");
        assert_eq!(layout::SCREEN_BUTTON.read(SCREEN), Some(0xdd29_f651), "Y's value");
        assert_eq!(at_site(action_command, 0), 1, "the command found");
        let name = layout::COMMAND_SLOT.read(FRAME).unwrap();
        assert_eq!(name_at(name), "FatalBlow");

        // (another prompt: the other buffer, so a read of the first still sees a whole name)
        show("X", "Talk").unwrap();
        at_site(action_command, 1);
        let next = layout::COMMAND_SLOT.read(FRAME).unwrap();
        assert_ne!(next, name);
        assert_eq!(name_at(next), "Talk");
        assert_eq!(name_at(name), "FatalBlow");

        clear();
        assert!(layout::COMMAND_SLOT.write(FRAME, 0x1234));
        assert!(layout::SCREEN_BUTTON.write(SCREEN, button_hash("B").unwrap()));
        assert_eq!(at_site(action_button, 1), 1);
        assert_eq!(at_site(action_command, 0), 0);
        assert_eq!(layout::SCREEN_BUTTON.read(SCREEN), button_hash("B"), "the game's again");
        assert_eq!(layout::COMMAND_SLOT.read(FRAME), Some(0x1234));
    }

    /// The per-frame update's entry: x0 the screen; the screen's re-read byte after it.
    fn update_asks() -> u8 {
        assert!(layout::SCREEN_REAPPLY.write(SCREEN, 0));
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        g.set_x(layout::UPDATE_SCREEN_REG, SCREEN);
        action_update(&mut g);
        layout::SCREEN_REAPPLY.read(SCREEN).unwrap()
    }

    #[test]
    fn the_ring_reads_again_while_a_prompt_is_held_and_once_after() {
        let _one = fresh();
        REAPPLY.store(false, Ordering::Release);
        assert_eq!(update_asks(), 0, "none held: the game's own changes alone");
        show("Y", "FatalBlow").unwrap();
        assert_eq!(update_asks(), 1);
        assert_eq!(update_asks(), 1, "every update while held: the game's writes do not undo it");
        clear();
        assert_eq!(update_asks(), 1, "once more, to draw the game's own again");
        assert_eq!(update_asks(), 0);
    }

    #[test]
    fn a_held_prompt_keeps_the_ring_open_and_opens_a_shut_one() {
        assert_eq!(close_step(false, Some(1)), (false, false), "none held: the game's own close");
        assert_eq!(close_step(false, Some(0)), (false, false));
        assert_eq!(close_step(true, Some(1)), (false, true), "open already: kept open");
        assert_eq!(close_step(true, Some(0)), (true, true), "shut: opened, and kept open");
        assert_eq!(close_step(true, None), (false, true), "a screen that cannot be read is not called");
    }

    #[test]
    fn each_button_s_value_is_its_name_s_hash() {
        for (name, value) in layout::BUTTONS {
            assert_eq!(crate::flags::hash(name.as_bytes()), value, "{name}: the enum's value is its name's hash");
        }
    }

    #[test]
    fn a_button_or_a_name_the_ring_cannot_show_is_refused() {
        let _one = fresh();
        assert_eq!(show("R", "Talk"), Err(PromptError::Button));
        assert_eq!(show("L", "Talk"), Err(PromptError::Button), "the ring draws no icon for L");
        assert_eq!(show("y", "Talk"), Err(PromptError::Button), "the Switch's button names, as written");
        assert_eq!(show("A", ""), Err(PromptError::Command));
        assert_eq!(show("A", &"x".repeat(64)), Err(PromptError::Command));
        assert_eq!(show("A", "Ta\0lk"), Err(PromptError::Command));
        assert!(show("A", &"x".repeat(63)).is_ok(), "63 bytes fit");
        assert!(held().is_some());
        show("Y", "FatalBlow").unwrap();
        assert_eq!(shown(), Some(("Y".to_owned(), "FatalBlow".to_owned())), "what a mod's tests see");
        clear();
        assert_eq!(shown(), None);
    }
}
