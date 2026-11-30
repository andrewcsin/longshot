//! What a save keeps of the mods' maps, and a mod's adventure (`content.adventure`).
//!
//! **The last arrival.** A mod's entrance is there only while its flag is set, and its flag is the session's: a save made after
//! an arrival at one names it as where Link starts, so loading it must find the entrance there, or the arrival never ends. So
//! the entrance he last came by is kept with the save (a store of the host's own, beside the mods': written as the game writes
//! its save), and its flag is set while the save loads.
//!
//! **An adventure.** In a save of the mod's own folder that it has not begun, Link is taken to its start once he is in play;
//! from then on, where its declaration says so, he is taken back when he comes to a map that is none of its own.

use game_sites::MainThread;

use crate::bindings::GameMode;
use crate::call::ModId;
use crate::manifest::Saves;
use crate::storage::{Scope, Storage};

use super::Services;

/// The host's store: a `+`, which no mod's id has.
const STORE: &str = "longshot/world+host";
/// The key of the last arrival: `"owner/name:Id"`.
const ARRIVAL: &str = "arrival";
/// Frames between two asks of an adventure's travel (3 s at 60).
const AGAIN: i64 = 180;

/// A travel to a mod's entrance asked for, until Link is there.
struct Asked {
    /// The entrance: `"owner/name:Id"`.
    to: String,
    /// Its map, by the game's name.
    map: String,
    /// A map has loaded since.
    loading: bool,
}

/// What the services keep of it.
#[derive(Default)]
pub(crate) struct AdventureService {
    attached: bool,
    asked: Option<Asked>,
    /// The save data the last arrival was read of ([`Storage::save_serial`]), and the entrance whose flag is set until play.
    serial: u32,
    restore: Option<String>,
    /// Link was out of play since: the load it is set for (a save is read while he still is).
    restoring: bool,
    /// The adventure that is played: its mod, and whether the game's opening is skipped.
    playing: Option<(ModId, bool)>,
    /// The frame of its last ask.
    last_ask: i64,
    /// The mods told they have one and play in the player's own saves.
    warned: Vec<ModId>,
}

impl AdventureService {
    /// The events skipped for the adventure that is played.
    pub(crate) fn skips(&self) -> &'static [&'static str] {
        if self.playing.as_ref().is_some_and(|(_, skip)| *skip) { &content::plan::adventure::OPENING } else { &[] }
    }
}

/// A string kept in the host's store.
fn kept(storage: &Storage, main: &MainThread, key: &str) -> Option<String> {
    let text = storage.get(main, STORE, Scope::Save, key).ok()??;
    content::json::parse(text.as_bytes()).ok()?.as_str().map(str::to_owned)
}

/// A string as JSON. (A reference is a mod's id and an entrance's: letters, digits and `/._-:`.)
fn quoted(s: &str) -> String {
    format!("\"{s}\"")
}

impl Services {
    /// A reference to a mod's entrance with its mod's name in it.
    pub(crate) fn arrival_name(caller: &ModId, reference: &str) -> String {
        if reference.starts_with(':') { format!("{caller}{reference}") } else { reference.to_owned() }
    }

    /// A travel to an entrance was asked for.
    pub(crate) fn arrival_asked(&self, to: String, map: &str) {
        self.adventure.borrow_mut().asked = Some(Asked { to, map: map.to_owned(), loading: false });
    }

    /// The last arrival followed and kept, and what was kept put back as a save loads.
    pub(crate) fn arrivals_step(&mut self, main: &MainThread) {
        if !self.content_has_arrivals() {
            return;
        }
        let mode = self.game_mode();
        let map = game_core::travel::current_map();
        let storage = self.storage.get_mut();
        let a = self.adventure.get_mut();
        if !std::mem::replace(&mut a.attached, true) {
            storage.attach(main, STORE, crate::manifest::Version::default());
        }
        if let Some(asked) = &mut a.asked {
            asked.loading |= mode == GameMode::Loading;
            if asked.loading && map.as_deref() == Some(asked.map.as_str()) {
                if let Err(e) = storage.set(main, STORE, Scope::Save, ARRIVAL, &quoted(&asked.to)) {
                    host_sys::log::warn(&format!("travel: the arrival at {} is not kept with the save: {e}", asked.to));
                }
                a.asked = None;
            }
        }
        let serial = storage.save_serial();
        if std::mem::replace(&mut a.serial, serial) != serial {
            a.restore = kept(storage, main, ARRIVAL);
            a.restoring = false;
            a.asked = None;
        }
        let Some(to) = a.restore.clone() else { return };
        if mode != GameMode::Play {
            a.restoring = true;
        } else if a.restoring {
            a.restore = None;
            return;
        }
        // (each frame of the load: the flags the save brings are put over the session's)
        let flag = self.content_arrival(&ModId::new(""), &to).and_then(|x| x.flag);
        if let (Some(flag), Some(mgr)) = (flag, game_core::flags::GameData::current()) {
            let h = super::game::flag_hash(&flag);
            if mgr.bool(h) == Some(false) {
                let _ = mgr.set_bool_queued(&mut game_core::call::OwnThread, h, true);
            }
        }
    }

    /// The adventure that is played: the first running mod's that has one and plays in saves of its own.
    fn adventure_now(&self) -> Option<(ModId, content::plan::Adventure)> {
        for (id, a) in self.content_adventures() {
            if self.manifest(id.as_str()).is_some_and(|m| m.saves == Saves::Separate) {
                return Some((id, a));
            }
            let mut s = self.adventure.borrow_mut();
            if !s.warned.contains(&id) {
                host_sys::log::warn(&format!(
                    "mods: {id}: its adventure is not played: a mod with one has saves = \"separate\" in its mod.toml"
                ));
                s.warned.push(id);
            }
        }
        None
    }

    /// The adventure's frame: its start, and Link kept in its maps.
    pub(crate) fn adventure_step(&mut self, main: &MainThread) {
        let now = self.adventure_now();
        let playing = now.as_ref().map(|(id, a)| (id.clone(), a.skip_opening));
        if self.adventure.get_mut().playing != playing {
            if let Some((id, _)) = &playing {
                host_sys::log::info(&format!("mods: {id}: its adventure is played"));
            }
            self.adventure.get_mut().playing = playing;
            self.rules_skips_changed();
        }
        let Some((id, a)) = now else { return };
        let frame = self.frame_no();
        if self.game_mode() != GameMode::Play || !self.storage.get_mut().save_open() {
            return;
        }
        let Some(map) = game_core::travel::current_map() else { return };
        let start = Self::arrival_name(&id, &a.start);
        let begun = format!("begun:{id}");
        let (last, is_begun) = {
            let storage = self.storage.get_mut();
            (kept(storage, main, ARRIVAL), kept(storage, main, &begun).is_some())
        };
        if !is_begun && last.as_deref() == Some(start.as_str()) {
            // (he is there: it has begun)
            let set = self.storage.get_mut().set(main, STORE, Scope::Save, &begun, &quoted("yes"));
            if let Err(e) = set {
                host_sys::log::warn(&format!("mods: {id}: its adventure's beginning is not kept with the save: {e}"));
                return;
            }
            if let Some(h) = a.time {
                game_core::debug::set_clock(&mut game_core::call::OwnThread, (h * 3600.0).round() as u64);
            }
            host_sys::log::info(&format!("mods: {id}: its adventure begins in {map}"));
            return;
        }
        if is_begun && (!a.stays || a.has(&map)) {
            return;
        }
        let s = self.adventure.get_mut();
        // (one asked for is given the time of a load before it is asked for again)
        if frame - s.last_ask < if s.asked.is_some() { 4 * AGAIN } else { AGAIN } {
            return;
        }
        s.last_ask = frame;
        // (back to where he last came by, when that is the adventure's)
        let own = format!("{id}:");
        let to = last.filter(|l| is_begun && l.starts_with(&own)).unwrap_or(start);
        let asked = match self.content_arrival(&id, &to) {
            Some(x) => self.arrival_ask(&to, &x).map(|_| ()),
            None => Err("no such entrance"),
        };
        match asked {
            Ok(()) if is_begun => {
                host_sys::log::info(&format!("mods: {id}: {map} is no map of its adventure's: to {to}"))
            }
            Ok(()) => host_sys::log::info(&format!("mods: {id}: a new game: to its adventure's start, {to}")),
            Err(why) => host_sys::log::warn(&format!("mods: {id}: its adventure's travel to {to}: {why}")),
        }
    }
}
