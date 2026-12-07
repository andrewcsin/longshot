//! The power menu's Save: the save manager asked for an autosave (`saves.request`, with [`REASON`]), then watched until the host has written the save. Asked from any thread; made
//! on the main thread at the frame's end ([`step`]). Only a save seen written counts: what follows it (Quit, Restart)
//! must never lose progress.

use std::sync::{Mutex, MutexGuard, PoisonError};

use crate::call::{self, Caller};
use crate::locations::Location;
use crate::mem;
use crate::state::Mode;

/// How long a save may take to be written before it counts as not made.
pub const WAIT_NS: i64 = 10_000_000_000;

/// The request's reason. The save manager holds every other one back while its timer runs (shortly after a load or a
/// save); this one is the player's own, so it is not.
const REASON: u64 = 0;
/// The component of the holder the save manager is (`saves.managerOf`).
const MANAGER: u64 = 12;
/// The manager's flags (bits 2 and 3: it takes no request) and its timer, seconds.
const FLAGS: u64 = 0x158;
const TIMER: u64 = 0x15c;

/// Where the latest save asked for is.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
enum At {
    /// None asked for yet.
    #[default]
    Idle,
    /// Asked for, the game not yet told.
    Asked,
    /// The game told; `before` the saves written until then.
    Waiting { before: u32, until: i64 },
    /// Written.
    Saved,
    /// Not made.
    Failed,
}

#[derive(Debug, Default)]
struct Save {
    /// Which request this is, counted from 1.
    run: u32,
    at: At,
}

impl Save {
    fn ask(&mut self) {
        // (one under way is the one asked for)
        if !matches!(self.at, At::Asked | At::Waiting { .. }) {
            self.run = self.run.wrapping_add(1);
            self.at = At::Asked;
        }
    }

    /// A frame: `can` whether the game is one to save now, `written` the saves written so far, `request` the game's own
    /// (false: not made).
    fn step(&mut self, now: i64, written: u32, can: impl FnOnce() -> bool, request: impl FnOnce() -> bool) {
        match self.at {
            At::Asked => {
                self.at = if can() && request() {
                    At::Waiting { before: written, until: now.saturating_add(WAIT_NS) }
                } else {
                    At::Failed
                };
            }
            At::Waiting { before, .. } if written != before => self.at = At::Saved,
            At::Waiting { until, .. } if now >= until => self.at = At::Failed,
            _ => {}
        }
    }

    fn status(&self) -> (u32, &'static str) {
        let state = match self.at {
            At::Idle => "",
            At::Asked | At::Waiting { .. } => "saving",
            At::Saved => "saved",
            At::Failed => "failed",
        };
        (self.run, state)
    }
}

static SAVE: Mutex<Save> = Mutex::new(Save { run: 0, at: At::Idle });

fn save() -> MutexGuard<'static, Save> {
    SAVE.lock().unwrap_or_else(PoisonError::into_inner)
}

/// A save asked for.
pub fn ask() {
    save().ask();
}

/// The latest save: which request, and `""` (none yet), `"saving"`, `"saved"` or `"failed"`.
#[must_use]
pub fn status() -> (u32, &'static str) {
    save().status()
}

/// A test's: the latest save as it says, `state` as [`status`] names it.
#[cfg(feature = "fake")]
pub fn set_for_tests(run: u32, state: &str) {
    *save() = Save {
        run,
        at: match state {
            "saving" => At::Asked,
            "saved" => At::Saved,
            "failed" => At::Failed,
            _ => At::Idle,
        },
    };
}

/// The game asked to save: false when this build or this moment has no save manager.
fn request(caller: &mut impl Caller) -> bool {
    let holder = mem::read_ptr(Location::saves_managerHolder.addr(), 0).and_then(|p| mem::read_ptr(p, 0));
    let Some(holder) = holder else { return false };
    let manager = match call::at(caller, Location::saves_managerOf, &[holder, MANAGER]) {
        Ok(m) if m != 0 => m,
        _ => return false,
    };
    host_sys::log::info(&format!(
        "save now: asking (the manager's flags {:#x}, timer {:?} s)",
        mem::read::<u32>(manager, FLAGS).unwrap_or(0),
        mem::read::<f32>(manager, TIMER),
    ));
    call::at(caller, Location::saves_request, &[manager, REASON, 0]).is_ok()
}

/// A frame's end, on the main thread.
pub fn step(caller: &mut impl Caller) {
    let mut s = save();
    if !matches!(s.at, At::Asked | At::Waiting { .. }) {
        return;
    }
    let before = s.at;
    // (not on the title, in a load or in a cutscene: there is no progress there to save)
    let can = || crate::state::read().is_some_and(|g| matches!(g.mode, Mode::Play | Mode::Paused));
    s.step(host_sys::time::now_ns(), host_sys::files::saves_published(), can, || request(caller));
    if s.at != before {
        host_sys::log::info(&format!("save now: {}", s.status().1));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn saved_only_once_a_save_is_written() {
        let mut s = Save::default();
        s.ask();
        s.step(0, 3, || true, || true);
        s.step(1, 3, || unreachable!(), || unreachable!());
        assert_eq!(s.status(), (1, "saving"));
        s.step(2, 4, || unreachable!(), || unreachable!());
        assert_eq!(s.status(), (1, "saved"));
    }

    #[test]
    fn failed_when_refused_or_never_written() {
        let mut s = Save::default();
        s.ask();
        s.step(0, 0, || false, || unreachable!());
        assert_eq!(s.status(), (1, "failed"));
        s.ask();
        s.step(0, 0, || true, || true);
        s.ask(); // (still the same one)
        s.step(WAIT_NS, 0, || unreachable!(), || unreachable!());
        assert_eq!(s.status(), (2, "failed"));
    }
}
