//! Heart containers, a system mod: how many of the eight boss heart containers Link has taken, so the pieces of heart
//! he found can be counted (ported from `host/oot_heart_containers.c`'s `hos_oot_heart_containers_taken` and
//! `hos_oot_heart_containers_want`).
//!
//! The game keeps the pieces Link holds (0 to 3) and nothing that counts the ones he found; the total comes from his
//! hearts and the containers he took ([`containers`], which reads the containers' placement ids from the
//! player's RomFS once, and their flags). The total is what `player.state()`'s `heartPieces` and the Discord status's
//! `{heart_pieces}` show: the game side (`oot::travel`'s map refresh, on the game's thread every 2 s) asks this mod's
//! count ([`taken`]) through `oot::travel::set_heart_containers_source`.
//!
//! On, the count is known once the ids are read; off, it is not, and the pieces of heart are not known either (the
//! game as shipped has no such count). The ids are read on a thread of their own at the first ask, which is the game
//! side's first refresh in a map (the C read them at the first `player.state()`).

pub mod containers;

use api::manifest::native;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{LazyLock, Mutex, PoisonError};

use crate::containers::Taken;
use api::journal::Live;
use api::mods::{Manifest, Mod, ModCx, ModError};
use oot::flags::GameData;

/// The mod's id.
pub const ID: &str = "system/heart-containers";

/// The mod runs: the count is given.
static ON: AtomicBool = AtomicBool::new(false);
/// Where each container's flag was found, kept between counts (the game's thread is the one reader).
static TAKEN: LazyLock<Mutex<Taken>> = LazyLock::new(|| Mutex::new(Taken::new()));

/// How many of the eight containers Link has taken: `None` while the mod is off, the ids are not read yet (the first
/// ask starts their read), there is no game data, or a flag cannot be read. The game's thread, every 2 s.
pub fn taken() -> Option<i32> {
    if !ON.load(Ordering::Acquire) {
        return None;
    }
    if !containers::ready() {
        containers::want();
        return None;
    }
    TAKEN.lock().unwrap_or_else(PoisonError::into_inner).taken(GameData::current())
}

/// The pieces of heart Link found in all, from his most life (quarter hearts), the containers he took and the pieces
/// he holds: `None` when they do not add up (the game side's sum, [`containers::pieces_total`]).
#[must_use]
pub fn pieces(max_life: i32, containers: i32, held: i32) -> Option<i32> {
    containers::pieces_total(max_life, containers, held)
}

/// The mod's manifest: its `mod.json`, read once.
static MANIFEST: LazyLock<Manifest> = LazyLock::new(|| {
    native::parse(include_str!("../mod.json"))
        .expect("game/mods/heart-containers/mod.json is a built-in mod's manifest")
        .manifest
});

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    MANIFEST.clone()
}

/// The Heart containers mod.
pub struct HeartContainers {
    manifest: Manifest,
}

/// The mod, for the compile-time list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(HeartContainers { manifest: manifest() })
}

impl Mod for HeartContainers {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        // (the game side takes one source for the run: this one, set at the first start; a later start finds it set)
        let _ = oot::travel::set_heart_containers_source(taken);
        ON.store(true, Ordering::Release);
        cx.journal().live(Live {
            what: "the heart containers' count".into(),
            undo: Box::new(|_, _| ON.store(false, Ordering::Release)),
        });
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn off_the_count_is_not_known() {
        ON.store(false, Ordering::Release);
        assert_eq!(taken(), None);
    }

    #[test]
    fn the_pieces_add_up() {
        assert_eq!(pieces(36, 5, 1), Some(5), "the Water Temple's save");
        assert_eq!(pieces(12, 1, 0), None);
    }

    #[test]
    fn the_manifest() {
        let m = manifest();
        assert_eq!(m.id, ID);
        assert!(m.settings.is_empty());
        assert!(m.permissions.contains(&"romfs.read"));
    }
}

#[cfg(test)]
mod manifest_tests {
    use super::*;

    #[test]
    fn its_mod_json_parses_and_its_keys_are_the_codes() {
        let n = native::parse(include_str!("../mod.json")).unwrap();
        assert_eq!(n.rust, env!("CARGO_PKG_NAME"));
        assert_eq!(n.manifest.id, ID);
        let keys: [&str; 0] = [];
        assert_eq!(native::keys(&n.manifest), keys);
    }
}
