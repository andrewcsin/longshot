//! Game settings, a system mod: where the game's own settings go in the Insert menu, by key (game/DESIGN.md,
//! "Settings").
//!
//! Every game setting is a system mod's [`SettingDecl`] now, with the key its menu row had (`longshot_options.ini`'s
//! line, `tests/test_menu_ini_keys.py`'s FROZEN: keys never change). Its row reaches the renderer through `game.h`
//! (`GameSettingRow`, `game_setting_row`) as an [`api::settings::MenuRow`], and the renderer only draws it. Where it goes is decided here,
//! in one table, [`LAYOUT`]: its tab, its section (a heading's id, or the tab's top), its weight, and the renderer row
//! it sits after or before. This is what the `MENU_MODULE` files of `gpu/vk/menu/` said with `menu::tab(...)`,
//! `heading(...)`, `menu::after/before(...)` and `.order(...)` for these rows, and what the hand-written table of
//! `vk_menu.cpp` said for the Debug tab's cheat rows; the places are the same, so the menu looks as it did.
//!
//! A mod's own declaration carries a section too (its place when this mod is off); [`lay_out`] puts the table's in
//! its stead, so a layout decision is made here alone, as `menu::place` did for a module's row.
//!
//! **Which rows move.** [`LAYOUT`] holds every row that moves into a system mod, with its owner. Every other row of
//! the menu stays the renderer's, described by its `MENU_MODULE` as today; [`RENDERER_ROWS`] lists those the game
//! side reads or that sit among the game's rows, and why each stays.
//!
//! **Sections.** The game's rows sit in the renderer's sections (`screen`, `detail`) and in one section of their own,
//! Accessibility, which only Colour vision used: [`HEADINGS`] lists it for the renderer to make, where
//! `gpu/vk/menu/colour_vision.cpp` made it.

use std::borrow::Cow;

use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::settings::{MenuRow, Section};

#[cfg(doc)]
use api::settings::SettingDecl;

/// The mod's id.
pub const ID: &str = "system/game-settings";

/// Where one game row goes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Placed {
    /// The row's key.
    pub key: &'static str,
    /// The system mod that declares it.
    pub owner: &'static str,
    /// Its tab.
    pub tab: &'static str,
    /// Its section's heading id, or empty for the tab's top.
    pub heading: &'static str,
    /// Its weight among the rows beside the same anchor (lower first).
    pub order: i32,
    /// The row it goes after, by key.
    pub after: Option<&'static str>,
    /// The row it goes before, by key.
    pub before: Option<&'static str>,
}

impl Placed {
    /// As the settings API's section.
    #[must_use]
    pub fn section(&self) -> Section {
        Section {
            tab: Cow::Borrowed(self.tab),
            heading: Cow::Borrowed(self.heading),
            order: self.order,
            after: self.after.map(Cow::Borrowed),
            before: self.before.map(Cow::Borrowed),
        }
    }
}

const fn at(
    key: &'static str,
    owner: &'static str,
    tab: &'static str,
    heading: &'static str,
    after: Option<&'static str>,
    before: Option<&'static str>,
    order: i32,
) -> Placed {
    Placed { key, owner, tab, heading, order, after, before }
}

/// The Gameplay tab's top, before Bug report (`gpu/vk/menu/gameplay.cpp`, `discord.cpp`).
const fn gameplay(key: &'static str, owner: &'static str, order: i32) -> Placed {
    at(key, owner, "gameplay", "", None, Some("bug_report"), order)
}

/// The Controls tab's top, before the Controls page's row (`walk.cpp`, `sprint.cpp`).
const fn controls(key: &'static str, owner: &'static str, order: i32) -> Placed {
    at(key, owner, "controls", "", None, Some("@Controls"), order)
}

/// The Graphics tab's Screen section, after Fullscreen monitor (`crt.cpp`, `widescreen.cpp`).
const fn screen(key: &'static str, owner: &'static str, order: i32) -> Placed {
    at(key, owner, "graphics", "screen", Some("fullscreen_monitor"), None, order)
}

/// The Debug tab's top, after Debug tools: the cheat rows by their place in the tools' panel (`vk_menu.cpp`'s rows
/// table, its `cheat` index times ten), Damage taken after Heart protection (`debug_tools.cpp`).
const fn debug(key: &'static str, owner: &'static str, after: &'static str, order: i32) -> Placed {
    at(key, owner, "debug", "", Some(after), None, order)
}

/// The owners.
pub mod owners {
    /// Field of view (`mods/fov`).
    pub const FOV: &str = "system/fov";
    /// Text speed and size (`mods/text`).
    pub const TEXT: &str = "system/text";
    /// Skip title screen and Skip opening (`mods/skip-title`).
    pub const SKIP_TITLE: &str = "system/skip-title";
    /// Discord status (the script system mod `mods/discord`).
    pub const DISCORD: &str = "system/discord";
    /// Sprint and walk (`mods/sprint-walk`).
    pub const SPRINT_WALK: &str = "system/sprint-walk";
    /// Widescreen UI and the HUD's placement (`mods/widescreen`).
    pub const WIDESCREEN: &str = "system/widescreen";
    /// Damage taken (`mods/damage`).
    pub const DAMAGE: &str = "system/damage";
    /// The Debug tab's cheat rows (`mods/cheats`).
    pub const CHEATS: &str = "system/cheats";
    /// The CRT filter (`mods/crt`).
    pub const CRT: &str = "system/crt";
    /// Colour vision (`mods/colour-vision`).
    pub const COLOUR_VISION: &str = "system/colour-vision";
    /// Shadows (`mods/shadows`).
    pub const SHADOWS: &str = "system/shadows";
    /// The area name banner (`mods/area-names`).
    pub const AREA_NAMES: &str = "system/area-names";
}

use owners as o;

/// Every game row and where it goes, by tab, in the menu's order. The orders and anchors are the `MENU_MODULE`s'.
pub const LAYOUT: &[Placed] = &[
    // ---- Graphics: Screen (after Fullscreen monitor), then Detail, then Accessibility ----
    screen("crt_filter", o::CRT, 30),
    screen("crt_lines", o::CRT, 40),
    screen("ultrawide_menus", o::WIDESCREEN, 50),
    screen("hud_layout", o::WIDESCREEN, 60),
    screen("hud_health_x", o::WIDESCREEN, 61),
    screen("hud_health_y", o::WIDESCREEN, 62),
    screen("hud_health_scale", o::WIDESCREEN, 63),
    screen("hud_buttons_x", o::WIDESCREEN, 64),
    screen("hud_buttons_y", o::WIDESCREEN, 65),
    screen("hud_buttons_scale", o::WIDESCREEN, 66),
    screen("hud_minimap_x", o::WIDESCREEN, 67),
    screen("hud_minimap_y", o::WIDESCREEN, 68),
    screen("hud_minimap_scale", o::WIDESCREEN, 69),
    screen("reset_hud_placement", o::WIDESCREEN, 70),
    // (Detail: Anisotropic filtering and Grass distance stay the renderer's, Shadow resolution after them)
    at("shadow_resolution", o::SHADOWS, "graphics", "detail", Some("grass_distance"), None, 0),
    at("shadow_steady_fit", o::SHADOWS, "graphics", "detail", Some("shadow_resolution"), None, 10),
    at("colour_vision", o::COLOUR_VISION, "graphics", "accessibility", None, None, 0),
    // ---- Gameplay: its top, before Bug report (Game speed 300, Game language 400 and Menu language 410 are the
    // renderer's, between them by weight) ----
    gameplay("field_of_view", o::FOV, 310),
    gameplay("text_speed", o::TEXT, 320),
    gameplay("text_size", o::TEXT, 330),
    gameplay("skip_title_screen", o::SKIP_TITLE, 340),
    gameplay("discord_status", o::DISCORD, 500),
    gameplay("area_name_banner", o::AREA_NAMES, 510),
    gameplay("skip_opening", o::SKIP_TITLE, 600),
    // ---- Controls: its top, before the Controls page (the camera's rows 110 to 180 are the renderer's) ----
    controls("walk_mode", o::SPRINT_WALK, 220),
    controls("walk_speed", o::SPRINT_WALK, 230),
    controls("sprint", o::SPRINT_WALK, 240),
    // ---- Debug: after Debug tools; the panel's action rows (Mark position, Teleport ...) stay the renderer's ----
    debug("heart_protection", o::CHEATS, "debug_tools", 0),
    debug("damage_taken", o::DAMAGE, "heart_protection", 20),
    debug("no-clip_flight", o::CHEATS, "debug_tools", 10),
    debug("free_camera", o::CHEATS, "debug_tools", 70),
    debug("movement_speed", o::CHEATS, "debug_tools", 110),
];

/// A section the game's rows need that no renderer module makes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Heading {
    /// Its tab.
    pub tab: &'static str,
    /// Its id.
    pub id: &'static str,
    /// Its title.
    pub label: &'static str,
    /// The section it goes after, by id.
    pub after: Option<&'static str>,
}

/// The sections the renderer makes for the game's rows (through `game.h`, beside the rows).
pub const HEADINGS: &[Heading] =
    &[Heading { tab: "graphics", id: "accessibility", label: "Accessibility", after: Some("hdr") }];

/// The renderer's sections the game's rows go into (made by the renderer's own modules).
pub const RENDERER_SECTIONS: &[(&str, &str)] = &[("graphics", "screen"), ("graphics", "detail")];

/// Rows that stay the renderer's, which the game side reads or which sit among the game's rows, and why. (Every row
/// of the menu not in [`LAYOUT`] stays the renderer's; these are the ones a reader would ask about.)
pub const RENDERER_ROWS: &[(&str, &str)] = &[
    ("game_speed", "the renderer's frame pacing; oot::video reads it as renderer option 0"),
    ("game_language", "written to language.txt by the renderer when the row is left; the game reads it at its start"),
    ("menu_language", "the Insert menu's own language"),
    ("camera_speed", "oot::video reads it as renderer option 48 (a core of the game's time and camera, no mod)"),
    ("disable_camera_centering", "oot::engine reads it as renderer option 45 at start (core)"),
    ("mouse_camera", "the host's mouse look (host/mouse_native.c), a host feature"),
    ("mouse_sensitivity", "the host's mouse look"),
    ("invert_mouse_vertical", "the host's mouse look"),
    ("invert_mouse_horizontal", "the host's mouse look"),
    ("invert_camera_x", "the host's input, the right stick turned around"),
    ("invert_camera_y", "the host's input, the right stick turned around"),
    ("debug_tools", "the Debug tab's switch: it gates the renderer's developer rows as well as the cheats"),
    ("autosave:", "oot::session's Transition autosave (core plumbing); no feature mod owns it yet"),
    ("@Mark position", "the Debug tools' panel's actions, drawn and pressed by the renderer's own ImGui"),
    ("@Return to mark", "the Debug tools' panel"),
    ("@Set time", "the Debug tools' panel"),
    ("@Inventory item", "the Debug tools' panel"),
    ("@Change quantity", "the Debug tools' panel"),
    ("@Teleport", "the Debug tools' panel"),
    ("@Switch age", "the Debug tools' panel"),
    ("@Inventory", "the Debug tools' panel"),
    ("anisotropic_filtering", "the renderer's samplers (Detail section)"),
    ("grass_distance", "the renderer's draws (Detail section)"),
];

/// The renderer rows the game's rows are anchored to.
pub const RENDERER_ANCHORS: &[&str] =
    &["bug_report", "@Controls", "fullscreen_monitor", "grass_distance", "debug_tools"];

/// Where the row of `key` goes, `None` for a row this mod does not place (a renderer's, or a mod's own page's).
#[must_use]
pub fn placed(key: &str) -> Option<&'static Placed> {
    LAYOUT.iter().find(|p| p.key == key)
}

/// The section the row of `key` goes in, `None` for a row this mod does not place.
#[must_use]
pub fn section(key: &str) -> Option<Section> {
    placed(key).map(Placed::section)
}

/// The game's rows laid out: each row this mod places gets its section from [`LAYOUT`] (when the row is its owner's:
/// another mod's setting with the same key is left where it said); the rest keep their own. How many were placed.
pub fn lay_out(rows: &mut [MenuRow]) -> usize {
    let mut n = 0;
    for r in rows.iter_mut() {
        if let Some(p) = placed(&r.key).filter(|p| p.owner == r.mod_id) {
            r.section = p.section();
            n += 1;
        }
    }
    n
}

/// Game settings: its table is what it brings; it has no setting, permission or site.
#[derive(Debug)]
pub struct GameSettings {
    manifest: Manifest,
}

impl GameSettings {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest() }
    }
}

impl Default for GameSettings {
    fn default() -> Self {
        Self::new()
    }
}

/// The mod's manifest. While it runs, the settings service lays the game's rows out with [`lay_out`] (given through
/// `ModApi::menu_layout`) before the menu gets them; turned off, each row goes where its own mod's declaration says (the same places, today).
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("Game settings"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(&[]),
        sites: Cow::Borrowed(&[]),
        settings: Cow::Borrowed(&[]),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

impl Mod for GameSettings {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        // (taken off by the journal when the mod stops: each row goes back to its own mod's place)
        cx.api.menu_layout(lay_out)?;
        Ok(())
    }
}

/// The mod's constructor, for `longshot-game`'s list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(GameSettings::new())
}

#[cfg(test)]
mod tests {
    use std::collections::BTreeSet;

    use api::settings::{SettingKind, SettingValue};

    use super::*;

    /// The keys of `tests/test_menu_ini_keys.py`'s FROZEN that are game rows, and the new one.
    const GAME_KEYS: &[&str] = &[
        "area_name_banner",
        "colour_vision",
        "crt_filter",
        "crt_lines",
        "damage_taken",
        "discord_status",
        "field_of_view",
        "hud_buttons_scale",
        "hud_buttons_x",
        "hud_buttons_y",
        "hud_health_scale",
        "hud_health_x",
        "hud_health_y",
        "hud_layout",
        "hud_minimap_scale",
        "hud_minimap_x",
        "hud_minimap_y",
        "shadow_resolution",
        "skip_opening",
        "skip_title_screen",
        "sprint",
        "text_size",
        "text_speed",
        "ultrawide_menus",
        "walk_mode",
        "walk_speed",
    ];

    #[test]
    fn every_key_once_and_never_both_sides() {
        let mut seen = BTreeSet::new();
        for p in LAYOUT {
            assert!(seen.insert(p.key), "{} placed twice", p.key);
            assert!(p.owner.starts_with("system/"), "{}", p.key);
            assert!(p.after.is_none() || p.before.is_none(), "{}: one anchor", p.key);
        }
        for (k, why) in RENDERER_ROWS {
            assert!(!seen.contains(k), "{k} both a game row and a renderer row");
            assert!(!why.is_empty());
        }
        for k in GAME_KEYS {
            assert!(seen.contains(k), "{k}: a game row of FROZEN with no place");
        }
    }

    #[test]
    fn every_anchor_and_section_is_known() {
        let keys: BTreeSet<&str> = LAYOUT.iter().map(|p| p.key).collect();
        for p in LAYOUT {
            for a in p.after.iter().chain(p.before.iter()) {
                assert!(keys.contains(a) || RENDERER_ANCHORS.contains(a), "{}: anchor {a} is no row", p.key);
            }
            if !p.heading.is_empty() {
                let made = HEADINGS.iter().any(|h| h.tab == p.tab && h.id == p.heading)
                    || RENDERER_SECTIONS.contains(&(p.tab, p.heading));
                assert!(made, "{}: section {} on {} is made by no one", p.key, p.heading, p.tab);
            }
        }
    }

    #[test]
    fn the_mods_of_this_change_declare_where_the_layout_puts_them() {
        let decls = [
            (sysmod_crt::ID, sysmod_crt::settings()),
            (sysmod_colour_vision::ID, sysmod_colour_vision::settings()),
            (sysmod_shadows::ID, sysmod_shadows::settings()),
        ];
        for (id, ds) in decls {
            for d in ds {
                let p = placed(&d.key).unwrap_or_else(|| panic!("{} has no place", d.key));
                assert_eq!(p.owner, id, "{}", d.key);
                assert_eq!(d.section, p.section(), "{}", d.key);
            }
        }
    }

    fn row(mod_id: &str, key: &str) -> MenuRow {
        MenuRow {
            mod_id: mod_id.to_owned(),
            key: key.to_owned(),
            label: String::new(),
            help: String::new(),
            kind: SettingKind::Toggle,
            section: Section {
                tab: Cow::Borrowed("mods"),
                heading: Cow::Borrowed(""),
                order: 0,
                after: None,
                before: None,
            },
            restart: false,
            preset_exempt: true,
            value: SettingValue::Bool(false),
            text: String::new(),
            format: api::settings::Format::PLAIN,
            default: SettingValue::Bool(false),
            shown: true,
        }
    }

    #[test]
    fn lay_out_places_its_owners_rows_only() {
        let mut rows =
            vec![row(owners::FOV, "field_of_view"), row("system/other", "field_of_view"), row("local/x", "anything")];
        assert_eq!(lay_out(&mut rows), 1);
        assert_eq!(rows[0].section.tab, "gameplay");
        assert_eq!(rows[0].section.before.as_deref(), Some("bug_report"));
        assert_eq!(rows[0].section.order, 310);
        assert_eq!(rows[1].section.tab, "mods", "another mod's key of the same name: its own place");
        assert_eq!(rows[2].section.tab, "mods");
    }
}
