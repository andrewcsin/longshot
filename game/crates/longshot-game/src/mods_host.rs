//! The Mods tab's side of the game for `longshot/mods-host` (`api::services::mods_host`): the loader's snapshot and
//! edits ([`crate::mods_page`]), the reload of the map, the menu's Restart, the cheats the folders bring
//! (`sysmod_cheats::tab`). The system mod `system/mods-tab` (`game/mods/mods-tab`, TypeScript) draws the tab with it.

use std::sync::Arc;

use api::loader::{Edit, TabSnapshot};
use api::services::host::{CheatLine, ModsTabHost};

/// The game's Mods tab.
pub struct Game;

impl ModsTabHost for Game {
    fn snapshot(&self, reading: bool) -> Arc<TabSnapshot> {
        crate::mods_page::latest(reading)
    }

    fn builder(&self) -> bool {
        host_sys::builder::has_channel()
    }

    fn safe_start(&self) -> u8 {
        crate::mods_page::safe_start_of(&crate::mods_page::latest(false))
    }

    fn edit(&self, e: Edit) {
        crate::mods_page::queue(e);
    }

    fn reload_map(&self) -> bool {
        let asked = api::services::reload::RELOAD.now();
        if asked {
            host_sys::log::info("mods: the Mods tab reloads the map");
        }
        asked
    }

    fn restart(&self) {
        // (the menu's Restart: everything saved, the window closed, the game started again; always posted)
        host_sys::log::info("menu: restart now, from the Mods tab");
        host_sys::renderer_settings::press("restart");
    }

    fn cheats(&self) -> Vec<CheatLine> {
        sysmod_cheats::tab::rows()
            .into_iter()
            .map(|r| CheatLine { name: r.name, folder: r.mod_folder, note: r.note, kind: r.kind, on: r.on })
            .collect()
    }

    fn cheat_set(&self, index: usize, on: bool) {
        sysmod_cheats::tab::ask(index, on);
    }
}
