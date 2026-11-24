//! Skip title screen, a system mod: a launch starts with the most recent saved game instead of the title screen
//! (ported from `host/oot_autoload.c` and the `menu.buttonWait` callback of `host/oot_sites.c`, with two of its bugs
//! fixed: game/DESIGN.md, "Fixed on the way" 1 and 2).
//!
//! The remake has one save the player chooses; the title screen and its file list need a press of A to carry on
//! with it, so the mod presses A as the game waits on each, and the game loads its own save. Off, the title screen
//! is the game's. [`machine`] decides when to press; [`told`] carries the game's waits from its sites; the mod
//! ([`SkipTitle`]) wires both to the game: the setting, the sites' handlers, the clock, the presses and the log.
//!
//! The C ran the machine at each controller read, on the input thread; the mod runs it at each acquire phase (once a
//! game frame), which the machine's timings (300 ms and more) do not notice.

pub mod machine;
pub mod slot;
pub mod told;

use std::borrow::Cow;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};

use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::services::native::SiteHandler;
use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};
use game_sites::SiteCx;
use oot::sysmods::skip_title as game;

use crate::machine::{Env, Machine, Wait};
use crate::told::Told;

/// The setting's key: the Gameplay tab's row, as `longshot_options.ini` holds it.
pub const KEY: &str = "skip_title_screen";
/// The row's old option number (`HOS_OPT_SKIP_TITLE`), for input movies recorded before.
pub const LEGACY_ID: u16 = 44;
/// Skip opening's key (the Insert menu's row; `HOS_OPT_SKIP_OPENING` was its number).
pub const OPENING_KEY: &str = "skip_opening";
/// Skip opening's old option number, for input movies.
pub const OPENING_LEGACY_ID: u16 = 52;
/// The sites whose waits the skip hears.
pub const SITES: [&str; 2] = ["menu.buttonWait", "menu.buttonWaitNoDecideAnim"];
/// The renderer's option that is 1 while the Insert menu is open (`rx_option(1, 0)` in the C).
const INSERT_MENU_OPTION: i32 = 1;
/// How long a press holds A (the C's `"0:A/200"`).
const PRESS_HOLD_NS: i64 = 200_000_000;

const PERMISSIONS: &[&str] = &["state.read", "input.write", "hooks.unsafe"];

/// The Gameplay tab's Skip opening row, as `game/menu/rows.c` had it: the knob `oot::session` reads at the opening's
/// sites.
#[must_use]
pub fn opening_setting() -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(OPENING_KEY),
        kind: SettingKind::Toggle,
        default: SettingValue::Bool(false),
        label: Cow::Borrowed("Skip opening"),
        help: Cow::Borrowed(
            "Skips the new-game opening (the story movie and Navi waking Link) and leaves later cutscenes, the Deku Tree \
             meeting, and the title screen alone.",
        ),
        section: Section {
            tab: Cow::Borrowed("gameplay"),
            heading: Cow::Borrowed(""),
            order: 600,
            after: None,
            before: Some(Cow::Borrowed("bug_report")),
        },
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: Some(OPENING_LEGACY_ID),
        shown_if: None,
        format: Format::PLAIN,
    }
}

/// Skip opening's value this run: `HOS_SKIP_OPENING` when it is set (a test run's, read by the switches' one rule:
/// empty, `0`, `false`, `off` or `no` in any case is off, anything else on), else the row's.
fn opening_on(cx: &mut ModCx<'_>) -> bool {
    opening_of(host_sys::paths::switch("HOS_SKIP_OPENING").as_deref(), || {
        cx.settings().get_bool(OPENING_KEY).unwrap_or(false)
    })
}

/// Skip opening from the switch's value `switch` (`None`: not set), else from the row.
fn opening_of(switch: Option<&str>, row: impl FnOnce() -> bool) -> bool {
    switch.map_or_else(row, |v| !oot::sysmods::switch_value_off(v))
}

/// The Gameplay tab's Skip title screen row, as `gpu/vk/menu/gameplay.cpp` had it.
#[must_use]
pub fn setting() -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(KEY),
        kind: SettingKind::Toggle,
        default: SettingValue::Bool(false),
        label: Cow::Borrowed("Skip title screen"),
        help: Cow::Borrowed(
            "Starts a launch with the most recent saved game: presses A on the title screen, its file list and its Yes as \
             soon as the game waits on each. Does nothing until the game has a save. Applies after a restart.",
        ),
        section: Section {
            tab: Cow::Borrowed("gameplay"),
            heading: Cow::Borrowed(""),
            order: 340,
            after: None,
            before: Some(Cow::Borrowed("bug_report")),
        },
        restart: true,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: Some(LEGACY_ID),
        shown_if: None,
        format: Format::PLAIN,
    }
}

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed("system/skip-title"),
        name: Cow::Borrowed("Skip title screen"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(PERMISSIONS),
        sites: Cow::Borrowed(&SITES),
        settings: Cow::Owned(vec![setting(), opening_setting()]),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

/// What the sites' handlers share with the mod: the waits told, and whether the sites still read anything.
#[derive(Debug, Default)]
struct Shared {
    told: Told,
    /// The skip waits for the title (the setting on, the skip not over): the handlers read the screen's name.
    watching: AtomicBool,
}

/// The Skip title screen mod.
pub struct SkipTitle {
    manifest: Manifest,
    machine: Machine,
    shared: Arc<Shared>,
    /// The sites' handlers and their journal entries, while they run.
    handlers: Vec<SiteHandler>,
}

/// The mod, for the compile-time list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(SkipTitle { manifest: manifest(), machine: Machine::new(), shared: Arc::default(), handlers: Vec::new() })
}

/// The host's clock in ms.
fn now_ms() -> i64 {
    host_sys::time::now_ns() / 1_000_000
}

/// `menu.buttonWait` and `menu.buttonWaitNoDecideAnim` (entry: a sequence node starts waiting for a press of a
/// screen's button, x0 the node): while the skip waits for the title, the screen's name is read and told. The
/// function goes on either way.
fn on_wait(shared: &Shared, cx: &mut SiteCx<'_, '_>) -> i32 {
    if shared.watching.load(Ordering::Acquire) {
        let screen = game::button_wait_screen(cx.guest());
        let which = shared.told.tell(&screen, now_ms());
        let name: String = screen.chars().take(40).collect();
        host_sys::log::info(&format!(
            "skip title: the game waits for a button of {name} at frame {}{}",
            host_sys::time::present_count(),
            if which.is_none() { ": not pressed there" } else { "" }
        ));
    }
    cx.next()
}

impl SkipTitle {
    /// Its handlers on the two sites, each journaled so a stop takes it off.
    fn hook(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        for name in SITES {
            let shared = Arc::clone(&self.shared);
            let handler =
                cx.api.site_handler(name, 0, Arc::new(move |cx: &mut SiteCx<'_, '_>| on_wait(&shared, cx)))?;
            self.handlers.push(handler);
        }
        Ok(())
    }

    /// The skip is over: the sites read nothing more, and their handlers come off.
    fn unhook(&mut self, cx: &mut ModCx<'_>) {
        self.shared.watching.store(false, Ordering::Release);
        for handler in self.handlers.drain(..) {
            cx.api.site_handler_remove(handler);
        }
    }
}

/// The machine's view of the game, for one frame.
struct GameEnv<'c, 'a> {
    cx: &'c mut ModCx<'a>,
}

impl Env for GameEnv<'_, '_> {
    fn setting_on(&mut self) -> bool {
        self.cx.settings().get_bool(KEY).unwrap_or(false)
    }

    fn start(&mut self) -> slot::Start {
        let newest = game::newest_save_here();
        slot::resolve(host_sys::paths::switch(slot::SWITCH).as_deref(), newest.as_ref().map(|s| s.path.as_path()))
    }

    fn menu_open(&mut self) -> bool {
        // (the Insert menu alone: a mod's window that has the input, the mod inspector opened on the title, holds the
        // player's keys and pads, and these presses are the mod's)
        host_sys::options::renderer(INSERT_MENU_OPTION, 0) != 0
    }

    fn player_seen(&mut self) -> bool {
        oot::player::seen_ns().is_some_and(|seen| host_sys::time::now_ns() - seen < oot::state::PLAYER_PRESENT_NS)
    }

    fn loading(&mut self) -> bool {
        oot::flags::GameData::current().and_then(oot::state::loading).unwrap_or(false)
    }

    fn newest_save(&mut self) -> Option<String> {
        game::newest_save_here().map(|s| s.path.display().to_string())
    }

    fn has_wait_sites(&mut self) -> bool {
        game::button_wait_sites()
    }

    fn frame(&mut self) -> i64 {
        host_sys::time::present_count()
    }

    fn tap(&mut self, presses: &str) {
        let button = match presses {
            machine::PRESS_DOWN => oot::pad::Button::DpadDown,
            machine::PRESS_UP => oot::pad::Button::DpadUp,
            _ => {
                debug_assert_eq!(presses, machine::PRESS, "A, or a move on the file list");
                oot::pad::Button::A
            }
        };
        oot::pad::press(button, host_sys::time::now_ns() + PRESS_HOLD_NS);
    }

    fn log(&mut self, line: &str) {
        host_sys::log::info(line);
    }
}

impl Mod for SkipTitle {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        // (Skip opening: oot::session's knob, read by the core's opening sites; the game's opening again when the mod
        // stops)
        oot::session::set_skip_opening(opening_on(cx));
        cx.journal().live(api::journal::Live {
            what: "Skip opening".into(),
            undo: Box::new(|_, _| oot::session::set_skip_opening(false)),
        });
        // (the row applies after a restart: off at the start, the sites are never hooked, and the machine ends at its
        // first frame)
        // (and with a slot the launcher chose, HOS_START_SLOT, for this run alone: the row is left as it is)
        if cx.settings().get_bool(KEY)? || host_sys::paths::switch(slot::SWITCH).is_some_and(|v| !v.trim().is_empty()) {
            self.shared.watching.store(true, Ordering::Release);
            self.hook(cx)?;
        }
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        if self.machine.finished() {
            return;
        }
        let told: Vec<Wait> = self.shared.told.take();
        self.machine.input(now_ms(), &told, &mut GameEnv { cx: &mut *cx });
        if self.machine.finished() {
            self.unhook(cx);
        }
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == OPENING_KEY {
            oot::session::set_skip_opening(opening_on(cx));
        }
    }

    fn stop(&mut self, _cx: &mut ModCx<'_>) {
        // (the handlers come off with the journal; a press already made runs out within its 200 ms)
        self.shared.watching.store(false, Ordering::Release);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_opening_switch_reads_as_every_switch() {
        for on in ["1", "TRUE", "2", " 1", "on", "Yes"] {
            assert!(opening_of(Some(on), || false), "{on:?}");
        }
        for off in ["", "0", "off", "False", " no "] {
            assert!(!opening_of(Some(off), || true), "{off:?}");
        }
        assert!(opening_of(None, || true), "not set: the row");
    }

    #[test]
    fn the_row_keeps_its_key_and_number() {
        let m = manifest();
        assert_eq!(m.id, "system/skip-title");
        // (Skip title screen, then Skip opening, which this mod carries too)
        assert_eq!(m.settings.len(), 2);
        let s = &m.settings[0];
        assert_eq!(s.key, "skip_title_screen");
        assert_eq!(s.legacy_id, Some(44));
        assert_eq!(s.store, Store::Options);
        assert!(s.restart);
        let o = &m.settings[1];
        assert_eq!(o.key, "skip_opening");
        assert_eq!(o.legacy_id, Some(52));
        assert_eq!(o.store, Store::Options);
        assert!(!o.restart);
        assert_eq!(m.sites.as_ref(), &SITES);
        assert!(m.permissions.contains(&"hooks.unsafe"));
    }

    #[test]
    fn a_wait_told_is_taken_once() {
        let shared = Shared::default();
        assert!(!shared.watching.load(Ordering::Acquire), "nothing read until the mod starts with the row on");
        assert_eq!(shared.told.tell("SystemLoadList_00", 5), Some(1));
        assert_eq!(shared.told.tell("Other_00", 6), None);
        assert_eq!(shared.told.take(), [Wait { screen: Some(1), begun_ms: 5 }, Wait { screen: None, begun_ms: 6 }]);
        assert!(shared.told.take().is_empty());
    }
}
