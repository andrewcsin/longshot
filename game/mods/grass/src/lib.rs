//! Grass, a system mod: how far the short grass blades reach, and each area's simulated turf (#2434: both were the
//! renderer's, `gpu/vk/grass_distance.h` and the Simulated turf page's `gpu/vk/menu/sim_turf_settings.h`).
//!
//! **Grass distance** (`grass_distance`: Game's, 2x, 3x, 4x). The game draws the short decorative blades (Kokiri
//! Forest's tufts, the moss on its stones) from patches a compute program picks around Link, whose scene buffer's word
//! 75 is the radius (22 m); each blade then goes through a random cut by its distance in both programs that draw it,
//! words 46 and 47 of their scene buffer giving a fade from 12 to 22 m. At n times the reach the radius is n times
//! as large and both fades n times as far: [`PROGRAMS`], each word a `gfx.programs.scaleConstant` hook on the copy the
//! GPU reads (never the game's memory), `reciprocal` on the fades' words, which hold a reciprocal. At Game's the mod
//! holds no hook, so the renderer copies nothing.
//!
//! **Simulated turf** ([`turf`]): the broad grass the fluid simulation animates. Its rows are the turf page's
//! (`sim_turf_settings`); the renderer keeps the page's link and the turf's buffers, whose sizes follow the demand.

pub mod turf;

use api::mods::{Mod, ModCx, ModError};
use api::settings::{Publish, SettingValue};
use api::value::Handle;
use game_core::locations::Location;
use turf::{Addrs, Config, Guest, Turf};

/// The mod's id.
pub const ID: &str = "system/grass";

/// Grass distance's key.
pub const GRASS_DISTANCE: &str = "grass_distance";
/// Use global multipliers' key.
pub const GLOBAL: &str = "sim_turf_global_multipliers";
/// The multipliers' keys, in the turf's words' order.
pub const MULTIPLIERS: [&str; turf::COUNT] = [
    "sim_turf_fade_start_multiplier",
    "sim_turf_density_multiplier",
    "sim_turf_minimum_blades_multiplier",
    "sim_turf_far_power_multiplier",
];
/// The area's values' keys, in the turf's words' order.
pub const VALUES: [&str; turf::COUNT] =
    ["sim_turf_fade_start", "sim_turf_density", "sim_turf_minimum_blades", "sim_turf_far_power"];
/// Reset current area's key.
pub const RESET: &str = "sim_turf_reset_area";

/// Why the area's rows are locked while no area's turf is ready.
pub const NO_AREA: &str = "Visit an area with simulated turf to tune it.";
/// Why Reset current area is locked while the area has no edits of its own.
pub const NOTHING_TO_RESET: &str = "This area has no edits of its own to reset.";

/// The rows locked for the turf's state (`ready`: an area's turf is ready; `edited`: it has edits of its own), each
/// key with why, `None` for one the player may change.
#[must_use]
pub fn locks(ready: bool, edited: bool) -> [(&'static str, Option<&'static str>); turf::COUNT + 1] {
    let area = (!ready).then_some(NO_AREA);
    let reset = if ready { (!edited).then_some(NOTHING_TO_RESET) } else { area };
    [(VALUES[0], area), (VALUES[1], area), (VALUES[2], area), (VALUES[3], area), (RESET, reset)]
}

/// The presets' file, beside `longshot_options.ini` (the renderer's page's, kept so players' presets carry over).
pub const PRESETS_FILE: &str = "sim_turf_settings.ini";

/// A word of a program's scene buffer (its `c3`) that Grass distance scales.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ProgramWord {
    /// The program's key, as the renderer's log names it.
    pub program: &'static str,
    /// The word in `c3`.
    pub word: u32,
    /// The word holds a reciprocal (a fade's): divided by the reach.
    pub reciprocal: bool,
}

/// The scene buffer the words are in (`c3`).
pub const BUFFER: u32 = 3;

/// The short blades' words: the compute program's radius, and both drawing programs' two fades.
pub const PROGRAMS: [ProgramWord; 5] = [
    ProgramWord { program: "383a566958350efe", word: 75, reciprocal: false },
    ProgramWord { program: "43ec86f35fd937b9", word: 46, reciprocal: true },
    ProgramWord { program: "43ec86f35fd937b9", word: 47, reciprocal: true },
    ProgramWord { program: "8a8304edb7bdf4bf", word: 46, reciprocal: true },
    ProgramWord { program: "8a8304edb7bdf4bf", word: 47, reciprocal: true },
];

/// The reach Grass distance's choice gives: 1 (Game's), 2, 3 or 4 times the game's; anything else the game's.
#[must_use]
pub fn reach(choice: i64) -> f64 {
    match choice {
        1..=3 => (choice + 1) as f64,
        _ => 1.0,
    }
}

/// A hook's options for `scaleConstant`.
#[must_use]
pub fn hook_options(w: &ProgramWord, factor: f64) -> serde_json::Value {
    serde_json::json!({ "buffer": BUFFER, "word": w.word, "factor": factor, "reciprocal": w.reciprocal })
}

/// The game's memory as the turf reads and writes it: bounded guest reads, writes that mark their pages.
struct Live;

impl Guest for Live {
    fn read(&self, addr: u64, out: &mut [u8]) -> bool {
        game_core::mem::read_bytes(addr, 0, out)
    }
    fn write(&mut self, addr: u64, bytes: &[u8]) -> bool {
        game_core::mem::write_bytes(addr, 0, bytes)
    }
}

fn addrs() -> Addrs {
    Addrs { manager: Location::turf_sceneManager.addr(), vtable: Location::turf_resourceVtable.addr() }
}

fn area() -> String {
    game_core::travel::perf_place().map
}

fn presets_path() -> Option<std::path::PathBuf> {
    host_sys::paths::options_file().and_then(|p| p.parent().map(|d| d.join(PRESETS_FILE)))
}

/// The presets written: through a file beside it, then moved over it, so a cut write leaves the old one.
fn save(text: &str) -> bool {
    let Some(path) = presets_path() else { return false };
    let temp = path.with_extension(format!("ini.tmp.{}", std::process::id()));
    let ok = std::fs::write(&temp, text).is_ok() && std::fs::rename(&temp, &path).is_ok();
    if !ok {
        let _ = std::fs::remove_file(&temp);
        host_sys::log::warn("simulated turf: could not save its presets");
    }
    ok
}

/// The mod: the Grass distance hooks (none at Game's) and the turf.
#[derive(Debug, Default)]
pub struct Grass {
    hooks: Vec<Handle>,
    reach: f64,
    turf: Turf,
    /// The values the mod last set the area's rows to, so its own sets told back are not taken for the player's.
    shown: [i64; turf::COUNT],
    /// The turf's state the rows' locks were last set for ([`locks`]), `None` before the first.
    locked_for: Option<(bool, bool)>,
}

fn int(cx: &mut ModCx<'_>, key: &str) -> i64 {
    cx.settings().get(key).map(|v| i64::of_value(&v)).unwrap_or(0)
}

impl Grass {
    /// The hooks made to follow the reach: released at Game's, made at the first other, their factor set after.
    fn follow_reach(&mut self, cx: &mut ModCx<'_>) {
        let reach = reach(int(cx, GRASS_DISTANCE));
        if reach == self.reach && (reach == 1.0 || !self.hooks.is_empty()) {
            return;
        }
        self.reach = reach;
        let mut gfx = cx.api.gfx();
        if reach == 1.0 {
            for h in self.hooks.drain(..) {
                gfx.release_hook(h);
            }
            return;
        }
        if self.hooks.is_empty() {
            for w in &PROGRAMS {
                match gfx.scale_constant(w.program, &hook_options(w, reach)) {
                    Ok(h) => self.hooks.push(h),
                    Err(e) => host_sys::log::warn(&format!("grass: program {} word {}: {e}", w.program, w.word)),
                }
            }
        } else {
            for &h in &self.hooks {
                if let Err(e) = gfx.set_factor(h, reach) {
                    host_sys::log::warn(&format!("grass: a hook's factor: {e}"));
                }
            }
        }
        host_sys::log::info(&format!("grass: Grass distance {reach}x"));
    }

    /// The area's rows set to the turf's values where they differ.
    fn show_values(&mut self, cx: &mut ModCx<'_>) {
        for (i, key) in VALUES.iter().enumerate() {
            let f = &turf::FIELDS[i];
            let v = self.turf.values[i].clamp(f.minimum, f.maximum);
            if self.shown[i] != v || int(cx, key) != v {
                self.shown[i] = v;
                if let Err(e) = cx.settings().set(key, &SettingValue::Int(v)) {
                    host_sys::log::warn(&format!("simulated turf: {key}: {e}"));
                }
            }
        }
    }

    /// The area's rows locked or unlocked as the turf's state says, when that changed.
    fn show_locks(&mut self, cx: &mut ModCx<'_>) {
        let now = (self.turf.ready(), self.turf.can_reset());
        if self.locked_for == Some(now) {
            return;
        }
        self.locked_for = Some(now);
        for (key, why) in locks(now.0, now.0 && now.1) {
            if let Err(e) = cx.settings().set_locked(key, why) {
                host_sys::log::warn(&format!("simulated turf: {key}: {e}"));
            }
        }
    }

    fn save_due(&mut self, force: bool) {
        if let Some(text) = self.turf.to_save(host_sys::time::now_ns(), force) {
            let ok = save(&text);
            self.turf.saved(ok);
        }
    }
}

impl Mod for Grass {
    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.reach = 1.0;
        self.follow_reach(cx);
        // (the presets from the file; the global switch and the multipliers are the settings')
        let mut cfg =
            presets_path().and_then(|p| std::fs::read_to_string(p).ok()).map(|t| Config::parse(&t)).unwrap_or_default();
        cfg.global = int(cx, GLOBAL) != 0;
        for (m, key) in cfg.multipliers.iter_mut().zip(MULTIPLIERS) {
            *m = int(cx, key).clamp(0, turf::MAX_FACTOR);
        }
        self.turf = Turf::new(cfg);
        for (s, key) in self.shown.iter_mut().zip(VALUES) {
            *s = int(cx, key);
        }
        self.locked_for = None;
        self.show_locks(cx);
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        if self.turf.tick(host_sys::time::now_ns(), &mut Live, addrs(), &area()) {
            self.show_values(cx);
        }
        self.show_locks(cx);
        self.save_due(false);
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        let now = host_sys::time::now_ns();
        let (a, here) = (addrs(), area());
        if key == GRASS_DISTANCE {
            self.follow_reach(cx);
        } else if key == GLOBAL {
            let on = int(cx, GLOBAL) != 0;
            self.turf.set_global(now, on, &mut Live, a, &here);
            self.show_values(cx);
        } else if let Some(i) = MULTIPLIERS.iter().position(|k| *k == key) {
            let v = int(cx, key);
            self.turf.set_multiplier(now, i, v, &mut Live, a, &here);
        } else if let Some(i) = VALUES.iter().position(|k| *k == key) {
            let v = int(cx, key);
            // (the mod's own set told back: nothing to do)
            if v == self.shown[i] {
                return;
            }
            self.shown[i] = v;
            if !self.turf.set_value(now, i, v, &mut Live, a, &here) {
                // (no area's turf ready: the row goes back)
                self.show_values(cx);
            }
        } else if key == RESET && self.turf.reset_area(now, &mut Live, a, &here) {
            self.save_due(true);
            self.show_values(cx);
        }
    }

    fn stop(&mut self, _cx: &mut ModCx<'_>) {
        // (the hooks go with the journal; the turf's words are put back as the game had them, the presets saved)
        self.turf.restore(&mut Live, addrs());
        self.save_due(true);
    }
}

api::native_mod!(Grass::default(), keys: [GRASS_DISTANCE, GLOBAL, RESET]);

#[cfg(test)]
mod tests;
