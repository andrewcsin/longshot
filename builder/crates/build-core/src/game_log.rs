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
/// The most of a run's log kept: its first [`HEAD`] bytes as they come, and its last [`TAIL`] (held in memory once the
/// head is full, written when the game ends), with a line between them saying how much was cut. A game that loops on a
/// line (a mod logging every frame) cannot fill the disk.
pub const HEAD: u64 = 48 << 20;
/// See [`HEAD`].
pub const TAIL: usize = 16 << 20;

/// A log file capped at a head and a tail ([`HEAD`], [`TAIL`]): the head is written as it comes; past it the most recent
/// `tail` bytes are kept in a ring, and [`Capped::finish`] writes the cut line and them.
pub struct Capped<W: std::io::Write> {
    out: W,
    head_left: u64,
    tail_max: usize,
    /// The ring (allocated once the head is full), `at` where the next byte goes, `full` once it has wrapped.
    ring: Vec<u8>,
    at: usize,
    full: bool,
    /// Bytes past the head, kept or not.
    past: u64,
}

impl<W: std::io::Write> Capped<W> {
    /// `out` capped at `head` bytes then the last `tail`.
    pub fn new(out: W, head: u64, tail: usize) -> Self {
        Capped { out, head_left: head, tail_max: tail, ring: Vec::new(), at: 0, full: false, past: 0 }
    }

    /// `b` logged: to the file while the head lasts, then into the ring.
    pub fn write(&mut self, mut b: &[u8]) {
        if self.head_left > 0 {
            let n = usize::try_from(self.head_left).unwrap_or(usize::MAX).min(b.len());
            let _ = self.out.write_all(&b[..n]);
            self.head_left -= n as u64;
            b = &b[n..];
        }
        if b.is_empty() || self.tail_max == 0 {
            self.past += b.len() as u64;
            return;
        }
        self.past += b.len() as u64;
        if self.ring.is_empty() {
            self.ring = vec![0; self.tail_max];
        }
        if b.len() >= self.tail_max {
            b = &b[b.len() - self.tail_max..];
        }
        let first = (self.tail_max - self.at).min(b.len());
        self.ring[self.at..self.at + first].copy_from_slice(&b[..first]);
        self.ring[..b.len() - first].copy_from_slice(&b[first..]);
        let end = self.at + b.len();
        self.full |= end >= self.tail_max;
        self.at = end % self.tail_max;
    }

    /// The cut line and the tail written, and the file flushed.
    pub fn finish(mut self) -> W {
        if self.past > 0 {
            let kept = if self.full { self.tail_max } else { self.at };
            let cut = self.past - kept as u64;
            if cut > 0 {
                let line = format!(
                    "\n[longshot-builder: the log is capped: {cut} bytes cut here, the last {kept} bytes of the run follow]\n"
                );
                let _ = self.out.write_all(line.as_bytes());
            }
            if self.full {
                let _ = self.out.write_all(&self.ring[self.at..]);
            }
            let _ = self.out.write_all(&self.ring[..self.at]);
        }
        let _ = self.out.flush();
        self.out
    }
}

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
    pub fn new(file: File, nowhere: bool) -> Option<StderrTee> {
        let (reader, writer) = std::io::pipe().ok()?;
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
        let copy_to = copy_to.filter(|_| !nowhere);
        let (tx, done) = std::sync::mpsc::channel();
        std::thread::Builder::new()
            .name("game-log".into())
            .spawn(move || {
                pump(reader, Capped::new(file, HEAD, TAIL), copy_to);
                let _ = tx.send(());
            })
            .ok()?;
        Some(StderrTee { saved, writer: Some(writer), done: Some(done) })
    }
}

/// Chunks of the game's output waiting for the copy (8 KiB each at most: 1 MiB in all).
const COPY_QUEUE: usize = 128;

/// Everything read from `game` written to `log`, at the pace the game writes it, and copied to `copy_to` by a thread of
/// its own through a bounded queue: a copy reader that is slow or never reads (a launcher that stopped reading its pipe)
/// never stalls the game. What does not fit in the queue is dropped and counted, and a line says how much when the copy
/// catches up. A copy reader that went away gets no more. Returns once `game` has ended (every write end closed).
fn pump(mut game: impl std::io::Read, mut log: Capped<File>, copy_to: Option<impl std::io::Write + Send + 'static>) {
    let copy = copy_to.and_then(|mut out| {
        let (tx, rx) = std::sync::mpsc::sync_channel::<Vec<u8>>(COPY_QUEUE);
        std::thread::Builder::new()
            .name("game-log-copy".into())
            .spawn(move || {
                for b in rx {
                    if out.write_all(&b).is_err() {
                        break;
                    }
                }
            })
            .ok()
            .map(|_| tx)
    });
    let mut copy = copy;
    let mut dropped = 0u64;
    let mut buf = [0u8; 8192];
    loop {
        match game.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => {
                log.write(&buf[..n]);
                let Some(tx) = copy.as_ref() else { continue };
                if dropped > 0 {
                    let line = format!("[longshot-builder: {dropped} bytes of the game's output not copied here: this reader was too slow; the log has them]\n");
                    match tx.try_send(line.into_bytes()) {
                        Ok(()) => dropped = 0,
                        Err(std::sync::mpsc::TrySendError::Full(_)) => {
                            dropped += n as u64;
                            continue;
                        }
                        Err(std::sync::mpsc::TrySendError::Disconnected(_)) => {
                            copy = None;
                            continue;
                        }
                    }
                }
                match tx.try_send(buf[..n].to_vec()) {
                    Ok(()) => {}
                    Err(std::sync::mpsc::TrySendError::Full(_)) => dropped += n as u64,
                    Err(std::sync::mpsc::TrySendError::Disconnected(_)) => copy = None,
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
            Err(_) => break,
        }
    }
    log.finish();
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

    #[test]
    fn a_copy_reader_that_never_reads_does_not_stall_the_game() {
        let d = std::env::temp_dir().join(format!("build-core-game-log-stall-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let log = File::create(d.join(NAME)).unwrap();
        // (the copy's pipe: its read end is held and never read, so it fills after 64 KiB and every write to it blocks)
        let (_never_read, copy_to) = std::io::pipe().unwrap();
        let (game, mut game_w) = std::io::pipe().unwrap();
        let (tx, rx) = std::sync::mpsc::channel();
        std::thread::spawn(move || {
            pump(game, Capped::new(log, HEAD, TAIL), Some(copy_to));
            let _ = tx.send(());
        });
        let line = [b'x'; 4096];
        let t = std::time::Instant::now();
        for _ in 0..1024 {
            std::io::Write::write_all(&mut game_w, &line).unwrap();
        }
        drop(game_w);
        rx.recv_timeout(std::time::Duration::from_secs(20)).expect("the game's writes stalled");
        assert!(t.elapsed() < std::time::Duration::from_secs(20));
        assert_eq!(std::fs::metadata(d.join(NAME)).unwrap().len(), 4 << 20);
        let _ = std::fs::remove_dir_all(&d);
    }

    fn capped(chunks: &[&[u8]], head: u64, tail: usize) -> String {
        let mut c = Capped::new(Vec::new(), head, tail);
        for b in chunks {
            c.write(b);
        }
        String::from_utf8(c.finish()).unwrap()
    }

    #[test]
    fn a_log_under_the_cap_is_whole() {
        assert_eq!(capped(&[b"abc", b"def"], 10, 4), "abcdef");
        assert_eq!(capped(&[b"abcdef", b"gh"], 6, 4), "abcdefgh");
    }

    #[test]
    fn a_log_past_the_cap_keeps_its_head_and_most_recent_tail() {
        let out = capped(&[b"head-", b"0123456789", b"ab", b"cdefg"], 5, 6);
        assert!(out.starts_with("head-\n[longshot-builder: the log is capped: 11 bytes cut here"), "{out}");
        assert!(out.ends_with("the last 6 bytes of the run follow]\nbcdefg"), "{out}");
        // (one write longer than the ring)
        let out = capped(&[b"hh", b"0123456789abcdef"], 2, 4);
        assert!(out.starts_with("hh\n") && out.ends_with("]\ncdef"), "{out}");
    }
}
