//! Safe start once, from the Mods tab: the player asks for the next start to be a Safe start (`HOS_NO_MODS`: the
//! `always` system mods alone, `mods.json` read and never written), and that start takes it. The ask is a file in the
//! user folder, [`FILE`], written by the tab's Safe start line ([`ask`], just before the menu's restart) and taken
//! (deleted) by the next start's loader config ([`take`]), so it holds for that start alone, whatever starts the game
//! again (the restart, the builder after a build, the player).

use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};

use host_sys::paths::{self, Dir};

/// The file in the user folder that asks for a Safe start at the next start.
pub const FILE: &str = "safe_start_once";

/// This start took the ask ([`take`]): its Safe start is the tab's, for this start alone.
static TAKEN: AtomicBool = AtomicBool::new(false);

/// The ask written into `dir`: whether it was.
pub fn ask_in(dir: &Path) -> bool {
    match std::fs::write(dir.join(FILE), b"the Mods tab's Safe start: the next start loads no mods, once\n") {
        Ok(()) => true,
        Err(e) => {
            host_sys::log::warn(&format!(
                "mods: Safe start could not be asked for ({}): {e}",
                dir.join(FILE).display()
            ));
            false
        }
    }
}

/// The ask in `dir` taken: whether there was one (it is deleted, so the start after this one has its mods again).
pub fn take_in(dir: &Path) -> bool {
    let path = dir.join(FILE);
    if !path.exists() {
        return false;
    }
    if let Err(e) = std::fs::remove_file(&path) {
        // (kept, it would ask again at every start: this start is not a Safe start, and the log says why)
        host_sys::log::warn(&format!(
            "mods: the Safe start asked for is not made: {} cannot be deleted: {e}",
            path.display()
        ));
        return false;
    }
    host_sys::log::info("mods: Safe start, as the Mods tab asked: no mods this start, once");
    true
}

/// The Mods tab's Safe start: the next start loads no mods. Any thread.
pub fn ask() -> bool {
    paths::dir(Dir::User).is_some_and(|d| ask_in(&d))
}

/// Whether this start is the Safe start the Mods tab asked for (taken: the next start is not); `set`: Safe start is set
/// for the game anyway (`HOS_NO_MODS`, which a restart keeps), so the ask is taken and the Safe start is not the tab's.
/// The loader config's, at `game_init`.
#[must_use]
pub fn take(set: bool) -> bool {
    let taken = paths::dir(Dir::User).is_some_and(|d| take_in(&d));
    TAKEN.store(taken && !set, Ordering::Relaxed);
    taken
}

/// Whether this start is the Safe start the Mods tab asked for (a restart starts the game with its mods again). Any
/// thread.
#[must_use]
pub fn taken() -> bool {
    TAKEN.load(Ordering::Relaxed)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_ask_is_taken_by_the_next_start_alone() {
        let dir = std::env::temp_dir().join(format!("longshot-safe-start-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        assert!(!take_in(&dir), "nothing asked");
        assert!(ask_in(&dir));
        assert!(take_in(&dir), "the next start is a Safe start");
        assert!(!take_in(&dir), "and the one after it is not");
        assert!(!ask_in(&dir.join("missing")), "a folder that is not there takes no ask");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
