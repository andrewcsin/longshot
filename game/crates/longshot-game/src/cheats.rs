//! The Cheats system mod's parts the host and the renderer reach: the Debug tab's actions (the Cheats page's buttons,
//! an input movie's replay of the old option 34, the live input file's `!cheat <n>` through `game_live_action`), each
//! through the mod's command so it is refused unless the mod runs with the Debug tools on; and the Mods tab's list of
//! cheats and their switches (`hos_cheat_info` and `hos_cheat_set`, `game.h`'s names: they were `game/cheats.c`'s).

use core::ffi::{c_char, c_int};
use std::collections::BTreeMap;
use std::ffi::CString;
use std::sync::atomic::{AtomicI32, Ordering};
use std::sync::{Mutex, PoisonError};

use sysmod_cheats::command::{self, Origin};
use sysmod_cheats::tab;

/// A Debug tab action (`code` as the menu made it: 2 to 4 mark/return/clock, 100 + hour, 200 + a pouch change, 999 an
/// age switch, an item edit...), taken at Link's next update: 1 taken, 0 refused or nothing. The renderer's thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_cheat_action(code: c_int) -> c_int {
    run(code, Origin::Menu)
}

/// The live input file's `"!cheat <action>"` (test runs): `host/nn_hid.c` stores the action here, `game.h`'s
/// `extern volatile int game_live_action`, and the game side takes it at the next acquire phase ([`take_live`]). 0
/// none. (An `AtomicI32` is laid out as the C's `int`.)
#[unsafe(no_mangle)]
#[allow(non_upper_case_globals, reason = "game.h's name for the C's int")]
pub static game_live_action: AtomicI32 = AtomicI32::new(0);

/// The live action stored since the last call, run as `!cheat <n>`'s (the live slot, taken at Link's next update).
/// The acquire phase's.
pub fn take_live() {
    let a = game_live_action.swap(0, Ordering::Relaxed);
    if a != 0 {
        run(a, Origin::Live);
    }
}

fn run(code: c_int, from: Origin) -> c_int {
    match command::run(i64::from(code), from) {
        Ok(Some(_)) => 1,
        Ok(None) => 0,
        Err(e) => {
            host_sys::log::warn(&format!("cheats: the action {code} is refused: {e}"));
            0
        }
    }
}

/// The texts handed to the renderer, each kept for the run: `hos_cheat_info`'s pointers stay valid as `game/cheats.c`'s
/// did (its list never changed during a run). The cheats' names, folders and notes are few, so a text is kept once.
static TEXTS: Mutex<BTreeMap<String, CString>> = Mutex::new(BTreeMap::new());

/// `text` as a C string that lives for the run (cut at a NUL, which no cheat's text holds).
fn kept(text: &str) -> *const c_char {
    let mut texts = TEXTS.lock().unwrap_or_else(PoisonError::into_inner);
    let c = texts.entry(text.to_owned()).or_insert_with(|| {
        let end = text.find('\0').unwrap_or(text.len());
        CString::new(&text[..end]).unwrap_or_default()
    });
    // (a CString's buffer does not move when the map moves the CString: the pointer stays valid while it is kept)
    c.as_ptr()
}

/// The Mods tab's cheat at place `i`: its name, its mod's folder, why it is not supported (or ""), its kind
/// (`MKWVK_CHEAT_*`: 0 heading, 1 data, 2 master, 3 not supported) and whether it runs; 1, or 0 past the list's end.
/// Any thread; the texts stay valid for the run.
///
/// # Safety
///
/// Each pointer null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn hos_cheat_info(
    i: c_int,
    name: *mut *const c_char,
    mod_folder: *mut *const c_char,
    note: *mut *const c_char,
    kind: *mut c_int,
    on: *mut c_int,
) -> c_int {
    let Some(row) = usize::try_from(i).ok().and_then(tab::row) else { return 0 };
    // SAFETY: the caller's contract.
    unsafe {
        for (p, text) in [(name, &row.name), (mod_folder, &row.mod_folder), (note, &row.note)] {
            if !p.is_null() {
                *p = kept(text);
            }
        }
        if !kind.is_null() {
            *kind = c_int::from(row.kind);
        }
        if !on.is_null() {
            *on = c_int::from(row.on);
        }
    }
    1
}

/// The player switches the cheat at place `i` on (1) or off (0): a data cheat's switch, made at the mod's next frame.
/// Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn hos_cheat_set(i: c_int, on: c_int) {
    if let Ok(i) = usize::try_from(i) {
        tab::ask(i, on != 0);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_kept_text_stays_where_it_was_handed_out() {
        let a = kept("Infinite/Moon Jump");
        for i in 0..100 {
            kept(&format!("cheat {i}"));
        }
        assert_eq!(kept("Infinite/Moon Jump"), a, "the same text, the same pointer");
        // SAFETY: test: a kept text lives for the run.
        assert_eq!(unsafe { core::ffi::CStr::from_ptr(a) }.to_str().unwrap(), "Infinite/Moon Jump");
    }

    #[test]
    fn past_the_list_there_is_no_cheat() {
        let mut kind = 7;
        // SAFETY: test: null texts are skipped, kind is a local.
        let got = unsafe {
            hos_cheat_info(
                -1,
                core::ptr::null_mut(),
                core::ptr::null_mut(),
                core::ptr::null_mut(),
                &raw mut kind,
                core::ptr::null_mut(),
            )
        };
        assert_eq!(got, 0);
        assert_eq!(kind, 7, "nothing written");
    }

    #[test]
    fn no_live_action_runs_nothing() {
        game_live_action.store(0, Ordering::Relaxed);
        take_live();
        assert_eq!(game_live_action.load(Ordering::Relaxed), 0);
    }
}
