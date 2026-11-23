//! The game side's hooks of the host's input and frame that are not the control bridge's: the input channel's live
//! action, the flight shortcut, the frame's numbers and the input movie's game hooks.

use core::ffi::{c_char, c_int};
use std::collections::BTreeMap;
use std::sync::OnceLock;

use crate::options::c_str;

// ---- input (host/nn_hid.c) ----

/// The action a line of the input channel asks for: `"!cheat <n>"` (the Cheats page's live action), else `None`.
#[must_use]
pub fn cheat_line(line: &str) -> Option<i32> {
    let rest = line.strip_prefix("!cheat ")?;
    // (atoi's reading: leading blanks, a sign, the digits; the rest ignored)
    let t = rest.trim_start();
    let end = t.char_indices().find(|&(i, c)| !(c.is_ascii_digit() || (i == 0 && (c == '-' || c == '+')))).map_or(t.len(), |(i, _)| i);
    t[..end].parse().ok()
}

/// A line of the input channel: `"!cheat <n>"` gives the Debug tab's live action, taken at Link's next update (it was
/// `hos_oot_live_action`, written by `nn_hid.c`). Other lines are the host's own. Any thread.
///
/// # Safety
///
/// `line` null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_input_line(line: *const c_char) {
    // SAFETY: the caller's contract.
    if let Some(a) = unsafe { c_str(line) }.and_then(cheat_line) {
        // (through the Cheats mod's command: refused unless it runs with the Debug tools on)
        crate::cheats::live(a);
    }
}

/// Whether the Debug tab's flight shortcut may act now (Link in play).
#[unsafe(no_mangle)]
pub extern "C" fn game_flight_shortcut_ready() -> c_int {
    c_int::from(oot::debug::flight_shortcut_ready())
}

// ---- the frame (host/nn_vi.c) ----

/// The camera's turn speed scale for this frame (Controls' Camera speed): 1 the game's own.
#[unsafe(no_mangle)]
pub extern "C" fn game_camera_scale() -> f32 {
    oot::video::camera_scale()
}

/// The game presented a frame, at `now_ns` on the host's clock, the host pacing at `cap` frames a second (after its
/// own `fps_refresh`): the real-time step's game part (`realtime_step`: the Camera and Game speed rows read, the
/// limiter, the engine's rate and the frame's seconds). The present's thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_presented(now_ns: i64, cap: u32) {
    oot::video::presented(now_ns, cap);
}

// ---- the input movie (host/input_movie.c) ----

/// Link's age now, `"child"` or `"adult"` (`""` when not known), for a movie's header. Static text.
#[unsafe(no_mangle)]
pub extern "C" fn game_movie_age() -> *const c_char {
    match oot::bridge::state() {
        Some(s) if s.child => c"child".as_ptr(),
        Some(_) => c"adult".as_ptr(),
        None => c"".as_ptr(),
    }
}

/// The settings an input movie may name by their old `HOS_OPT_*` number: the number to the setting's key, from the
/// native system mods' declarations.
fn legacy_keys() -> &'static BTreeMap<u16, String> {
    static KEYS: OnceLock<BTreeMap<u16, String>> = OnceLock::new();
    KEYS.get_or_init(|| {
        let mut m = BTreeMap::new();
        for (_, ctor) in crate::NATIVE_MODS {
            let instance = ctor();
            for d in instance.manifest().settings.iter() {
                if let Some(n) = d.legacy_id {
                    m.insert(n, d.key.to_string());
                }
            }
        }
        m
    })
}

/// A setting a movie recorded by its old number (`HOS_OPT_*`), set by key as the menu sets it (at the next acquire
/// phase): 1 set, 0 no such setting.
#[unsafe(no_mangle)]
pub extern "C" fn game_movie_setting(legacy_id: c_int, value: c_int) -> c_int {
    // (the old option 34 is the Cheats mod's command, not a setting)
    if u16::try_from(legacy_id).ok().and_then(sysmod_cheats::command::by_legacy_id).is_some() {
        return crate::cheats::game_cheat_action(value);
    }
    let Some(key) = u16::try_from(legacy_id).ok().and_then(|n| legacy_keys().get(&n)) else { return 0 };
    c_int::from(crate::menu::set(key, value))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_cheat_line_reads_its_number_as_atoi_did() {
        assert_eq!(cheat_line("!cheat 1003"), Some(1003));
        assert_eq!(cheat_line("!cheat  42x"), Some(42));
        assert_eq!(cheat_line("!cheat -1"), Some(-1));
        assert_eq!(cheat_line("!cheat x"), None);
        assert_eq!(cheat_line("!dump"), None);
    }
}
