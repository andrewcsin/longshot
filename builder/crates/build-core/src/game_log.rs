//! The game's log file, opened by the builder (docs/dev/reference/sandbox.md, "Files the builder hands the game"):
//! when the game has nowhere to log to (no stderr, `/dev/null`, or Steam's own log pipe), the builder turns the logs
//! of the runs before over (`longshot_log.txt` to `.1.txt` ... `.4.txt`, the last run's with the player's name out),
//! makes a fresh `longshot_log.txt` and gives it to the game as its standard error, so the confined game never opens,
//! moves or names a file in its logs folder. The game is told where it is (`LONGSHOT_LOG_PATH`, for its crash record);
//! a game started without the builder still does all of this itself (host/hos_main.c).

use std::fs::File;
use std::io::IsTerminal;
use std::path::{Path, PathBuf};

/// The variable the game is told its log's path in.
pub const PATH_VAR: &str = "LONGSHOT_LOG_PATH";
/// The log's name.
pub const NAME: &str = "longshot_log.txt";

/// Whether the game would have nowhere to log to with the builder's standard error (host/hos_main.c's rule): none or
/// `/dev/null` (Windows: no handle, or not a file, a pipe or a console), or Steam's pipe (Steam's markers, and a
/// standard input that is not a terminal). A terminal, a file the player chose, or another program's pipe keep it.
#[must_use]
#[allow(unsafe_code)]
pub fn wanted() -> bool {
    let err = std::io::stderr();
    if err.is_terminal() {
        return false;
    }
    #[cfg(unix)]
    {
        use std::os::fd::AsRawFd;
        // SAFETY: a zeroed stat is a valid one; fstat writes it whole or fails.
        let mut st: libc::stat = unsafe { std::mem::zeroed() };
        let ok = unsafe { libc::fstat(err.as_raw_fd(), &raw mut st) } == 0;
        if !ok {
            return true;
        }
        let kind = st.st_mode & libc::S_IFMT;
        if kind == libc::S_IFREG || kind == libc::S_IFSOCK {
            return false;
        }
        if kind == libc::S_IFIFO {
            let steam = std::env::var_os("SteamGameId").is_some() || std::env::var_os("SteamAppId").is_some();
            return steam && !std::io::stdin().is_terminal();
        }
        // (a character device that is no terminal: /dev/null)
        true
    }
    #[cfg(windows)]
    {
        use std::os::windows::io::AsRawHandle;
        use windows_sys::Win32::Storage::FileSystem::{FILE_TYPE_UNKNOWN, GetFileType};
        let h = err.as_raw_handle();
        // SAFETY: GetFileType on a handle value (a bad one says unknown).
        let kind = if h.is_null() { FILE_TYPE_UNKNOWN } else { unsafe { GetFileType(h as _) } };
        kind == FILE_TYPE_UNKNOWN
    }
}

/// The logs of the runs before turned over in `dir` (the last run's put through `redact`) and a fresh log made:
/// its path and the file. `None` when it cannot be made (the game then keeps the builder's standard error).
pub fn open(dir: &Path, redact: &dyn Fn(&str) -> String) -> Option<(PathBuf, File)> {
    std::fs::create_dir_all(dir).ok()?;
    let at = |k: u32| if k == 0 { dir.join(NAME) } else { dir.join(format!("longshot_log.{k}.txt")) };
    for k in (1..=4).rev() {
        let _ = std::fs::rename(at(k - 1), at(k));
    }
    if let Ok(text) = std::fs::read(at(1)) {
        let out = redact(&String::from_utf8_lossy(&text));
        let _ = std::fs::write(at(1), out);
    }
    let path = at(0);
    let f = std::fs::OpenOptions::new().write(true).create(true).truncate(true).open(&path).ok()?;
    Some((path, f))
}

/// The builder's own standard error pointed at a file until dropped: what the game it starts inherits (Linux) or
/// what its relay writes to (Windows), the builder's own lines during the run with it.
pub struct StderrTo {
    #[cfg(unix)]
    saved: Option<std::os::fd::OwnedFd>,
    #[cfg(windows)]
    saved: Option<std::os::windows::io::RawHandle>,
    _file: File,
}

impl StderrTo {
    /// Standard error to `file` from now.
    #[allow(unsafe_code)]
    pub fn new(file: File) -> StderrTo {
        #[cfg(unix)]
        {
            use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
            // SAFETY: plain calls on descriptors this process holds; the copy is owned below.
            let copy = unsafe { libc::fcntl(2, libc::F_DUPFD_CLOEXEC, 3) };
            let saved = (copy >= 0).then(|| unsafe { OwnedFd::from_raw_fd(copy) });
            // SAFETY: as above.
            if saved.is_some() && unsafe { libc::dup2(file.as_raw_fd(), 2) } < 0 {
                return StderrTo { saved: None, _file: file };
            }
            StderrTo { saved, _file: file }
        }
        #[cfg(windows)]
        {
            use std::os::windows::io::AsRawHandle;
            use windows_sys::Win32::System::Console::{GetStdHandle, STD_ERROR_HANDLE, SetStdHandle};
            // SAFETY: plain calls; the file stays open while this lives.
            let before = unsafe { GetStdHandle(STD_ERROR_HANDLE) };
            let ok = unsafe { SetStdHandle(STD_ERROR_HANDLE, file.as_raw_handle() as _) } != 0;
            StderrTo { saved: ok.then_some(before as _), _file: file }
        }
    }
}

impl Drop for StderrTo {
    #[allow(unsafe_code)]
    fn drop(&mut self) {
        #[cfg(unix)]
        if let Some(s) = self.saved.take() {
            use std::os::fd::AsRawFd;
            // SAFETY: dup2 back onto 2 from the copy, which is closed after.
            unsafe { libc::dup2(s.as_raw_fd(), 2) };
        }
        #[cfg(windows)]
        if let Some(h) = self.saved.take() {
            use windows_sys::Win32::System::Console::{STD_ERROR_HANDLE, SetStdHandle};
            // SAFETY: the handle that was standard error before.
            unsafe { SetStdHandle(STD_ERROR_HANDLE, h as _) };
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_runs_before_turn_over_and_the_last_is_redacted() {
        let d = std::env::temp_dir().join(format!("build-core-game-log-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        std::fs::write(d.join(NAME), "home /home/ann\n").unwrap();
        std::fs::write(d.join("longshot_log.1.txt"), "older").unwrap();
        let (p, _f) = open(&d, &|s| s.replace("ann", "<user>")).unwrap();
        assert_eq!(p, d.join(NAME));
        assert_eq!(std::fs::read_to_string(d.join("longshot_log.1.txt")).unwrap(), "home /home/<user>\n");
        assert_eq!(std::fs::read_to_string(d.join("longshot_log.2.txt")).unwrap(), "older");
        assert_eq!(std::fs::read_to_string(&p).unwrap(), "");
        let _ = std::fs::remove_dir_all(&d);
    }
}
