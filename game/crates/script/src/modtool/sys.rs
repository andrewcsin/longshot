//! What the mod tool needs of the system beyond Rust's standard library: random bytes, the host's name, whether a
//! process is alive, a process started on its own, and the control bridge's connection (a Unix socket on Linux, a
//! named pipe on Windows, read with a time limit). The only `unsafe` of the tool: each block is one system call, with
//! its `SAFETY:` line.
#![allow(unsafe_code)]

use std::io::{self, Read, Write};
use std::process::Command;
use std::time::Duration;

/// `n` random bytes from the system (`/dev/urandom`; Windows' `RtlGenRandom`).
pub(super) fn random_bytes(n: usize) -> io::Result<Vec<u8>> {
    let mut b = vec![0u8; n];
    #[cfg(windows)]
    {
        #[link(name = "advapi32")]
        unsafe extern "system" {
            #[link_name = "SystemFunction036"]
            fn RtlGenRandom(buffer: *mut u8, length: u32) -> u8;
        }
        for chunk in b.chunks_mut(1 << 16) {
            // SAFETY: the chunk is valid for writes of its length, which fits a u32.
            if unsafe { RtlGenRandom(chunk.as_mut_ptr(), chunk.len() as u32) } == 0 {
                return Err(io::Error::other("RtlGenRandom failed"));
            }
        }
    }
    #[cfg(not(windows))]
    {
        std::fs::File::open("/dev/urandom")?.read_exact(&mut b)?;
    }
    Ok(b)
}

/// The machine's name (`""` when the system does not say).
pub(super) fn hostname() -> String {
    if cfg!(windows) {
        return std::env::var("COMPUTERNAME").unwrap_or_default();
    }
    std::fs::read_to_string("/proc/sys/kernel/hostname")
        .map(|s| s.trim().to_string())
        .or_else(|_| std::env::var("HOSTNAME"))
        .unwrap_or_default()
}

/// Whether the process `pid` is alive (one of another user's counts: it is there).
pub(super) fn pid_alive(pid: u32) -> bool {
    #[cfg(unix)]
    {
        unsafe extern "C" {
            fn kill(pid: i32, sig: i32) -> i32;
        }
        let Ok(pid) = i32::try_from(pid) else { return false };
        // SAFETY: signal 0 sends nothing: the call only checks the process exists and may be signalled.
        let r = unsafe { kill(pid, 0) };
        r == 0 || io::Error::last_os_error().raw_os_error() == Some(1)
    }
    #[cfg(windows)]
    {
        use std::ffi::c_void;
        unsafe extern "system" {
            fn OpenProcess(access: u32, inherit: i32, pid: u32) -> *mut c_void;
            fn GetExitCodeProcess(process: *mut c_void, code: *mut u32) -> i32;
            fn CloseHandle(handle: *mut c_void) -> i32;
        }
        const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;
        const STILL_ACTIVE: u32 = 259;
        // SAFETY: a handle opened, read and closed here; a null handle is not used.
        unsafe {
            let h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
            if h.is_null() {
                return false;
            }
            let mut code = 0u32;
            let alive = GetExitCodeProcess(h, &raw mut code) != 0 && code == STILL_ACTIVE;
            CloseHandle(h);
            alive
        }
    }
}

/// A command made to start on its own: its own process group (Linux), detached from our console in a group of its own
/// (Windows), so the game `longshot mod run` starts outlives the command.
pub(super) fn detach(cmd: &mut Command) {
    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        cmd.process_group(0);
    }
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const DETACHED_PROCESS: u32 = 0x0000_0008;
        const CREATE_NEW_PROCESS_GROUP: u32 = 0x0000_0200;
        cmd.creation_flags(DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP);
    }
}

/// The control bridge's connection.
pub(super) struct Stream {
    #[cfg(unix)]
    inner: std::os::unix::net::UnixStream,
    #[cfg(windows)]
    inner: std::fs::File,
}

impl Stream {
    /// A connection to the bridge at `path`: a Unix socket's path, or a pipe's name (`\\.\pipe\` added when missing).
    /// A busy pipe is waited for (the bridge keeps one instance waiting), five seconds at most.
    pub(super) fn connect(path: &str) -> io::Result<Self> {
        #[cfg(unix)]
        {
            Ok(Self { inner: std::os::unix::net::UnixStream::connect(path)? })
        }
        #[cfg(windows)]
        {
            const ERROR_PIPE_BUSY: i32 = 231;
            let name = if path.starts_with(r"\\.\pipe\") { path.to_string() } else { format!(r"\\.\pipe\{path}") };
            let mut last = io::Error::from(io::ErrorKind::NotFound);
            for _ in 0..50 {
                match std::fs::OpenOptions::new().read(true).write(true).open(&name) {
                    Ok(f) => return Ok(Self { inner: f }),
                    Err(e) if e.raw_os_error() == Some(ERROR_PIPE_BUSY) => {
                        last = e;
                        std::thread::sleep(Duration::from_millis(100));
                    }
                    Err(e) if e.kind() == io::ErrorKind::NotFound => return Err(e),
                    Err(e) => return Err(io::Error::new(io::ErrorKind::ConnectionRefused, e)),
                }
            }
            Err(last)
        }
    }

    /// All of `b` written.
    pub(super) fn write_all(&mut self, b: &[u8]) -> io::Result<()> {
        self.inner.write_all(b)?;
        self.inner.flush()
    }

    /// What came in, waiting `wait` at most (`None`: until something comes): `Ok(Some(0))` at the end,
    /// `Ok(None)` when nothing came in the time.
    pub(super) fn read_some(&mut self, buf: &mut [u8], wait: Option<Duration>) -> io::Result<Option<usize>> {
        #[cfg(unix)]
        {
            self.inner.set_read_timeout(wait.map(|w| w.max(Duration::from_millis(1))))?;
            match self.inner.read(buf) {
                Ok(n) => Ok(Some(n)),
                Err(e) if matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut) => Ok(None),
                Err(e) if e.kind() == io::ErrorKind::Interrupted => Ok(None),
                Err(e) => Err(e),
            }
        }
        #[cfg(windows)]
        {
            use std::os::windows::io::AsRawHandle;
            unsafe extern "system" {
                fn PeekNamedPipe(
                    pipe: *mut std::ffi::c_void,
                    buffer: *mut u8,
                    size: u32,
                    read: *mut u32,
                    avail: *mut u32,
                    left: *mut u32,
                ) -> i32;
            }
            let start = std::time::Instant::now();
            loop {
                let mut avail = 0u32;
                // SAFETY: a look at the pipe's open handle (alive while self is), nothing read into a buffer.
                let ok = unsafe {
                    PeekNamedPipe(
                        self.inner.as_raw_handle().cast(),
                        std::ptr::null_mut(),
                        0,
                        std::ptr::null_mut(),
                        &raw mut avail,
                        std::ptr::null_mut(),
                    )
                };
                if ok == 0 {
                    return Ok(Some(0));
                }
                if avail > 0 {
                    let n = buf.len().min(avail as usize);
                    return self.inner.read(&mut buf[..n]).map(Some);
                }
                if wait.is_some_and(|w| start.elapsed() >= w) {
                    return Ok(None);
                }
                std::thread::sleep(Duration::from_millis(10));
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn random_bytes_are_as_many_as_asked() {
        assert_eq!(random_bytes(0).unwrap().len(), 0);
        let a = random_bytes(32).unwrap();
        let b = random_bytes(32).unwrap();
        assert_eq!(a.len(), 32);
        assert_ne!(a, b);
    }

    #[test]
    fn this_process_is_alive() {
        assert!(pid_alive(std::process::id()));
    }

    #[cfg(unix)]
    #[test]
    fn a_line_comes_through_a_socket() {
        let dir = std::env::temp_dir().join(format!("longshot-modtool-sock-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("s");
        let listener = std::os::unix::net::UnixListener::bind(&path).unwrap();
        let server = std::thread::spawn(move || {
            let (mut c, _) = listener.accept().unwrap();
            c.write_all(b"hello\n").unwrap();
        });
        let mut s = Stream::connect(path.to_str().unwrap()).unwrap();
        let mut buf = [0u8; 64];
        let mut got = Vec::new();
        while !got.ends_with(b"\n") {
            if let Some(n) = s.read_some(&mut buf, Some(Duration::from_secs(5))).unwrap() {
                assert!(n > 0);
                got.extend_from_slice(&buf[..n]);
            }
        }
        assert_eq!(got, b"hello\n");
        server.join().unwrap();
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
