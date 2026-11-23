//! The typed game access the system mods are written with, and the published values (knobs) of their outcome sites.
//!
//! The system mods (game/DESIGN.md, "Core and system mods": text speed and size, Field of view, Damage taken, sprint
//! and walk, widescreen UI, Skip title and autoload, cheats, heart containers, shadows, Voice language, area names,
//! Discord) are not features of this crate: each is a mod of its own, built on the `api` crate. What is here is what
//! such a mod's logic needs from the game, so that it is written with no raw offset: the registers its sites hand
//! over, readers and writers of the game's records, calls into the game, and the parts of its logic that are about the
//! game's own numbers. The API's services wrap these for the mods.
//!
//! Each feature's site callbacks (`host/oot_sites.c`, `host/oot_wide_sites.c`) are here as plain functions over the
//! site's registers, which the mod's own handler calls through the API: they are **not** installed by the core, since
//! a mod owns its non-outcome sites itself. The one exception is an outcome site (`HOS_SITE_OUTCOME` in
//! `game/sites.def`), which nothing may set at run time: Voice language's `options.voiceWritten`. Its engine callback
//! is here ([`voice::on_options_voice_written`]), installed by the core at start, and reads a [`knobs`] value the API
//! sets.
//!
//! | Feature | Module |
//! |---|---|
//! | Field of view (`host/oot_fov.c`) | [`fov`] |
//! | Text speed and Text size (`host/oot_text_step.c`, `oot_text_size.c`) | [`text`] |
//! | Damage taken (`host/oot_damage.c`) | [`damage`] |
//! | Sprint and walk (`host/oot_sprint.c`) | [`sprint`] |
//! | Widescreen UI (`host/oot_wide_sites.c`, `hos_wide_ui.c`, `hos_wide_size.h`) | [`widescreen`] |
//! | Skip title screen (`host/oot_autoload.c`) | [`skip_title`] |
//! | Cheats (`host/cheats.c`) | [`cheats`] |
//! | Heart containers (`host/oot_heart_containers.c`) | [`hearts`] |
//! | Shadow resolution and steady sun shadows (`host/oot_shadow.c`, `oot_shadow_fit.c`) | [`shadows`] |
//! | Voice language (`host/oot_voice.c`) | [`voice`], [`knobs`] |
//! | Area names (`host/oot_area_names.c`) | [`area_names`] |
//! | Discord (what `host/discord_rpc.c` reads from the game) | [`discord`] |

use crate::layout::sysmods::shared as layout;
use crate::mem;

pub mod area_names;
pub mod cheats;
pub mod damage;
pub mod discord;
pub mod fov;
pub mod hearts;
pub mod knobs;
pub mod shadows;
pub mod skip_title;
pub mod sprint;
pub mod text;
pub mod voice;
pub mod widescreen;

/// Whether an event (a conversation, a cutscene) is running: the event manager has an active event, the field the
/// game's `SeqQueryIsEventRunning` reads. No event manager reads as none.
#[must_use]
pub fn event_running() -> bool {
    let Some(holder) = mem::read_ptr(layout::EVENT_MGR_HOLDER, 0) else { return false };
    let Some(events) = mem::read_ptr(holder, 0) else { return false };
    layout::EVENT_ACTIVE.read_ptr(events).is_some()
}

/// Whether an environment switch's value is "off" (the host's one rule, `env_value_off`): empty or blank, or `0`,
/// `false`, `off` or `no` in any case, with spaces around.
#[must_use]
pub fn switch_value_off(v: &str) -> bool {
    let v = v.trim_matches(|c| c == ' ' || c == '\t' || c == '\r' || c == '\n');
    v.is_empty() || ["0", "false", "off", "no"].iter().any(|w| v.eq_ignore_ascii_case(w))
}

/// An environment switch read as on or off (the host's `env_on_or`): `otherwise` when it is not set.
#[must_use]
pub fn switch_on_or(name: &str, otherwise: bool) -> bool {
    host_sys::paths::switch(name).map_or(otherwise, |v| !switch_value_off(&v))
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    #[test]
    fn a_switch_is_off_as_the_host_reads_it() {
        for v in ["", " ", "0", "false", "OFF", " No\r\n"] {
            assert!(switch_value_off(v), "{v:?}");
        }
        for v in ["1", "yes", "nope", "0x"] {
            assert!(!switch_value_off(v), "{v:?}");
        }
    }

    #[test]
    fn an_unset_switch_is_the_default() {
        fake::reset();
        assert!(switch_on_or("HOS_SYSMODS_TEST_UNSET", true));
        fake::set_switch("HOS_SYSMODS_TEST_SET", "0");
        assert!(!switch_on_or("HOS_SYSMODS_TEST_SET", true));
    }

    #[test]
    fn an_event_runs_while_the_manager_has_one() {
        fake::reset();
        fake::map(layout::EVENT_MGR_HOLDER, 8);
        fake::map(0x9000_0000, 0x100);
        assert!(!event_running(), "no manager yet");
        fake::write_u64(layout::EVENT_MGR_HOLDER, 0x9000_0000);
        fake::write_u64(0x9000_0000, 0x9000_0010);
        assert!(!event_running());
        fake::write_u64(0x9000_0010 + layout::EVENT_ACTIVE.offset(), 0x9000_0080);
        assert!(event_running());
    }
}
