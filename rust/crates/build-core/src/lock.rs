//! One build at a time in a work folder.
//!
//! Two builds in one folder share its lift, its object cache and its lists: the second finds the lift done and
//! compiles again every object the first has not cached yet, and one can delete or cut short the other's files. So the
//! second stops at once, saying so. A lock, not a file that says so: it goes with the process that held it however that
//! ended, so a stopped build never keeps the next one out.

use crate::error::IoContext;
use crate::{Error, Result};
use std::fs::{File, OpenOptions, TryLockError};
use std::path::Path;

/// The lock's file in the work folder.
pub const FILE: &str = "longshot-build.lock";

/// A work folder held by this build, until this is dropped (or the process ends).
#[derive(Debug)]
pub struct WorkLock {
    _file: File,
}

impl WorkLock {
    /// The work folder `work` held, or the player told another build is using it.
    pub fn take(work: &Path) -> Result<WorkLock> {
        std::fs::create_dir_all(work).at(work)?;
        let path = work.join(FILE);
        let file = OpenOptions::new().create(true).append(true).open(&path).at(&path)?;
        match file.try_lock() {
            Ok(()) => Ok(WorkLock { _file: file }),
            Err(TryLockError::WouldBlock) => Err(Error::player(
                "work_folder_busy",
                format!(
                    "Another build is using the work folder {}. Wait for it to end (or stop it), then build again.",
                    work.display()
                ),
            )),
            Err(TryLockError::Error(e)) => Err(Error::io(&path, e)),
        }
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
        let _ = std::fs::remove_dir_all(&d);
    }
}
