//! The game's log file, made by the builder (docs/dev/reference/sandbox.md, "Files the builder hands the game"): at
//! every start of the game but a `--prepare-shaders` run, the builder turns the logs of the runs before over
//! (`longshot_log.txt` to `.1.txt` ... `.4.txt`, the last run's with the player's name out), makes a fresh
//! `longshot_log.txt`, and copies everything the game writes to its standard error into it ([`StderrTee`]) and to the
//! standard error the builder was given (a terminal, the launcher's file, a pipe a player chose), unless that is nowhere
//! ([`nowhere`]: none, `/dev/null`, Steam's own log pipe). So the confined game never opens, moves or names a file in its
//! logs folder, and a terminal still sees what the game says. The game is told where its log is (`LONGSHOT_LOG_PATH`,
//! for its crash record); the game only runs started by the builder (host/hos_main.c `started_by_builder`), and it opens
//! no log of its own.

use std::fs::File;
use std::io::IsTerminal;
use std::path::{Path, PathBuf};

/// The variable the game is told its log's path in.
pub const PATH_VAR: &str = "LONGSHOT_LOG_PATH";
/// The log's name.
pub const NAME: &str = "longshot_log.txt";

/// Whether the builder's standard error is nowhere to copy the game's lines to: none or `/dev/null` (Windows: no
/// handle, or not a file, a pipe or a console), or Steam's pipe (Steam's markers, and a standard input that is not a
/// terminal: a sink the player cannot see). A terminal, a file the player chose, or another program's pipe get the copy.
#[must_use]
#[allow(unsafe_code)]
pub fn nowhere() -> bool {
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

/// The builder's own standard error made a pipe until dropped, whose every byte a thread of the builder's writes to the
/// game's log and, unless it is [`nowhere`], to the standard error the builder had: what the game it starts inherits
/// (Linux) or what its relay writes to (Windows), the builder's own lines during the run with it. Dropped once the game
/// has ended: the standard error is put back and what is still in the pipe is written (for at most 2 s, should a
/// process the game left behind keep the pipe open).
pub struct StderrTee {
    #[cfg(unix)]
    saved: Option<std::os::fd::OwnedFd>,
    #[cfg(windows)]
    saved: Option<std::os::windows::io::RawHandle>,
    writer: Option<std::io::PipeWriter>,
    done: Option<std::sync::mpsc::Receiver<()>>,
}

impl StderrTee {
    /// Standard error copied to `file` (and to itself, unless `nowhere`) from now. `None` when the pipe or the switch
    /// could not be made: the builder's standard error is left as it was.
    #[allow(unsafe_code)]
    pub fn new(mut file: File, nowhere: bool) -> Option<StderrTee> {
        use std::io::{Read, Write};
        let (mut reader, writer) = std::io::pipe().ok()?;
        #[cfg(unix)]
        let (saved, copy_to) = {
            use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
            // SAFETY: plain calls on descriptors this process holds; each copy is owned below.
            let copy = unsafe { libc::fcntl(2, libc::F_DUPFD_CLOEXEC, 3) };
            if copy < 0 {
                return None;
            }
            let saved = unsafe { OwnedFd::from_raw_fd(copy) };
            let out = saved.try_clone().ok().map(File::from);
            // SAFETY: as above: the pipe's write end onto 2 (2 is not close-on-exec: the game inherits it).
            if unsafe { libc::dup2(writer.as_raw_fd(), 2) } < 0 {
                return None;
            }
            (Some(saved), out)
        };
        #[cfg(windows)]
        let (saved, copy_to) = {
            use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
            use windows_sys::Win32::Foundation::{DUPLICATE_SAME_ACCESS, DuplicateHandle, HANDLE};
            use windows_sys::Win32::System::Console::{GetStdHandle, STD_ERROR_HANDLE, SetStdHandle};
            use windows_sys::Win32::System::Threading::GetCurrentProcess;
            // SAFETY: plain calls; the pipe's write end stays open while this lives, the copy is owned by the File.
            let before = unsafe { GetStdHandle(STD_ERROR_HANDLE) };
            let mut dup: HANDLE = std::ptr::null_mut();
            let out = (!before.is_null()
                && unsafe {
                    DuplicateHandle(GetCurrentProcess(), before, GetCurrentProcess(), &raw mut dup, 0, 0, DUPLICATE_SAME_ACCESS)
                } != 0)
                .then(|| File::from(unsafe { OwnedHandle::from_raw_handle(dup as _) }));
            if unsafe { SetStdHandle(STD_ERROR_HANDLE, writer.as_raw_handle() as _) } == 0 {
                return None;
            }
            (Some(before as _), out)
        };
        let mut copy_to = copy_to.filter(|_| !nowhere);
        let (tx, done) = std::sync::mpsc::channel();
        std::thread::Builder::new()
            .name("game-log".into())
            .spawn(move || {
                let mut buf = [0u8; 8192];
                loop {
                    match reader.read(&mut buf) {
                        Ok(0) => break,
                        Ok(n) => {
                            let _ = file.write_all(&buf[..n]);
                            // (a reader that went away costs the game nothing: no more copies)
                            if copy_to.as_mut().is_some_and(|o| o.write_all(&buf[..n]).is_err()) {
                                copy_to = None;
                            }
                        }
                        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
                        Err(_) => break,
                    }
                }
                let _ = file.flush();
                let _ = tx.send(());
            })
            .ok()?;
        Some(StderrTee { saved, writer: Some(writer), done: Some(done) })
    }
}

impl Drop for StderrTee {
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
        // (the builder's write end closed: the thread ends when the game's copies have closed too)
        drop(self.writer.take());
        if let Some(done) = self.done.take() {
            let _ = done.recv_timeout(std::time::Duration::from_secs(2));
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
