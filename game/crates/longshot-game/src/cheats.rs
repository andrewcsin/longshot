//! The Cheats system mod's parts the host and the renderer reach: the Debug tab's actions (the Cheats page's buttons,
//! an input movie's replay of the old option 34, the control bridge's `!cheat <n>`), each through the mod's command so
//! it is refused unless the mod runs with the Debug tools on; and the Mods tab's list of cheats and their switches
//! (`hos_cheat_info` and `hos_cheat_set` were host/cheats.c's).

use core::ffi::{c_char, c_int};

use sysmod_cheats::command::{self, Origin};
use sysmod_cheats::tab;

/// A Debug tab action (`code` as the menu made it: 2 to 4 mark/return/clock, 100 + hour, 200 + a pouch change, 999 an
/// age switch, an item edit...), taken at Link's next update: 1 taken, 0 refused or nothing. The renderer's thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_cheat_action(code: c_int) -> c_int {
    run(code, Origin::Menu)
}

/// `!cheat <n>`'s action (the live slot).
pub(crate) fn live(code: c_int) -> c_int {
    run(code, Origin::Live)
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

/// One cheat of the Mods tab's list, as the renderer shows it: texts cut at their buffer, NUL-terminated.
#[repr(C)]
pub struct GameCheatRow {
    /// Its name.
    pub name: [c_char; 128],
    /// Its mod's folder name.
    pub mod_folder: [c_char; 128],
    /// Why it is not supported, or empty.
    pub note: [c_char; 128],
    /// 0 heading, 1 data, 2 master, 3 not supported.
    pub kind: c_int,
    /// 1 when it runs.
    pub on: c_int,
}

fn put(out: &mut [c_char; 128], text: &str) {
    // (cut on a character boundary)
    let mut end = text.len().min(out.len() - 1);
    while !text.is_char_boundary(end) {
        end -= 1;
    }
    for (o, b) in out.iter_mut().zip(&text.as_bytes()[..end]) {
        *o = *b as c_char;
    }
    out[end] = 0;
}

/// How many cheats the list has now. Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_cheat_count() -> c_int {
    c_int::try_from(tab::rows().len()).unwrap_or(c_int::MAX)
}

/// The cheat at place `i` into `out`: 1, or 0 past the list's end. Any thread.
///
/// # Safety
///
/// `out` null or a writable `GameCheatRow`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_cheat_info(i: c_int, out: *mut GameCheatRow) -> c_int {
    // SAFETY: the caller's contract.
    let Some(out) = (unsafe { out.as_mut() }) else { return 0 };
    let Some(row) = usize::try_from(i).ok().and_then(tab::row) else { return 0 };
    put(&mut out.name, &row.name);
    put(&mut out.mod_folder, &row.mod_folder);
    put(&mut out.note, &row.note);
    out.kind = c_int::from(row.kind);
    out.on = c_int::from(row.on);
    1
}

/// The player switches the cheat at place `i` on (1) or off (0): made at the mod's next frame. Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_cheat_set(i: c_int, on: c_int) {
    if let Ok(i) = usize::try_from(i) {
        tab::ask(i, on != 0);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_text_is_cut_on_a_character_and_ended() {
        let mut b = [1 as c_char; 128];
        put(&mut b, "Infinite/Moon Jump");
        assert_eq!(b[18], 0);
        let long = "é".repeat(100);
        put(&mut b, &long);
        assert_eq!(b[126], 0, "126 bytes: 63 whole characters");
    }
}
