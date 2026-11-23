//! One build at a time in a work folder, and in a game folder.
//!
//! Two builds in one folder share its lift, its object cache and its lists: the second finds the lift done and
//! compiles again every object the first has not cached yet, and one can delete or cut short the other's files. So the
//! second stops at once, saying so. A lock, not a file that says so: it goes with the process that held it however that
//! ended, so a stopped build never keeps the next one out. Two builds into one game folder from two work folders
//! would swap their files in over each other's, and one's romfs index over the other's: the game folder has a lock of
//! its own ([`GameLock`]).

use crate::error::IoContext;
use crate::{Error, Result};
use std::fs::{File, OpenOptions, TryLockError};
use std::path::Path;

/// The lock's file in the work folder.
pub const FILE: &str = "longshot-builder.lock";

/// A work folder held by this build, until this is dropped (or the process ends).
#[derive(Debug)]
pub struct WorkLock {
    _file: File,
}

impl WorkLock {
    /// The work folder `work` held, or the player told another build is using it.
    pub fn take(work: &Path) -> Result<WorkLock> {
        Ok(WorkLock { _file: hold(work, FILE, "work_folder_busy", "work folder")? })
    }
}

/// The lock's file in a game folder.
pub const GAME_FILE: &str = ".longshot-builder.lock";

/// A game folder held by this build (its files swapped in, its romfs index written), until this is dropped.
#[derive(Debug)]
pub struct GameLock {
    _file: File,
}

impl GameLock {
    /// The game folder `out` held (made if missing), or the player told another build is writing it.
    pub fn take(out: &Path) -> Result<GameLock> {
        Ok(GameLock { _file: hold(out, GAME_FILE, "game_folder_busy", "game folder")? })
    }
}

fn hold(dir: &Path, name: &str, code: &'static str, what: &str) -> Result<File> {
    std::fs::create_dir_all(dir).at(dir)?;
    let path = dir.join(name);
    let file = OpenOptions::new().create(true).append(true).open(&path).at(&path)?;
    match file.try_lock() {
        Ok(()) => Ok(file),
        Err(TryLockError::WouldBlock) => Err(Error::player(
            code,
            format!(
                "Another build is using the {what} {}. Wait for it to end (or stop it), then build again.",
                dir.display()
            ),
        )),
        Err(TryLockError::Error(e)) => Err(Error::io(&path, e)),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_second_build_is_refused_until_the_first_lets_go() {
        let d = std::env::temp_dir().join(format!("build-core-lock-{}", std::process::id()));
        let first = WorkLock::take(&d).unwrap();
        assert!(matches!(WorkLock::take(&d), Err(Error::Player { code: "work_folder_busy", .. })));
        drop(first);
        drop(WorkLock::take(&d).unwrap());
        let game = GameLock::take(&d).unwrap();
        assert!(matches!(GameLock::take(&d), Err(Error::Player { code: "game_folder_busy", .. })));
        drop(game);
        drop(GameLock::take(&d).unwrap());
        let _ = std::fs::remove_dir_all(&d);
    }
}
