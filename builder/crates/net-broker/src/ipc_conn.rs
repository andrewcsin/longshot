//! A local connection's thread (`longshot/ipc`): the endpoint resolved, connected within the open's timeout, then bytes
//! moved both ways until either end closes: what the game queued (SEND, in order) is written, what comes is sent back as
//! DATA of at most [`IPC_MESSAGE_MAX`], within the mod's [`crate::IPC_RATE`]. CLOSED: `ok` when the other end ended it or
//! the game closed it, `failed` when it broke or nothing listens there, the stop's own result otherwise.

use std::time::{Duration, Instant};

use crate::engine::{Ctx, opened};
use crate::ipc::{self, Place};
use crate::wire::NetResult;
use crate::{IPC_MESSAGE_MAX, IPC_TIMEOUT_MS};

pub(crate) fn run(ctx: &Ctx) {
    let url = ctx.open.url.clone();
    let (result, why) = match ipc::resolve(&url, &*ctx.inner.cfg.env) {
        Err((r, why)) => {
            ctx.send(opened(r, 0, &url, "", ""));
            (r, why)
        }
        Ok(place) => {
            let timeout = if ctx.open.timeout_ms == 0 { IPC_TIMEOUT_MS } else { ctx.open.timeout_ms };
            let until = Instant::now() + Duration::from_millis(u64::from(timeout));
            serve(ctx, &url, place, until)
        }
    };
    ctx.hold(None);
    ctx.finish(result, if result == NetResult::Ok { 1000 } else { 1006 }, &why);
}

/// The result and reason of a connection that is closing (the game's close: `ok`).
fn stop_result(ctx: &Ctx) -> (NetResult, String) {
    let (r, _, why) = ctx.stop_info();
    if r == NetResult::Ok { (r, "closed".into()) } else { (r, why) }
}

/// A connect that did not happen: OPENED says so, and its result ends the connection.
fn refused(ctx: &Ctx, url: &str, r: NetResult, why: String) -> (NetResult, String) {
    ctx.send(opened(r, 0, url, "", ""));
    (r, why)
}

/// Whether a Unix socket's peer, running as `peer`, may be talked to by this process, running as `me`: the same user, or
/// root (a system service's socket). Anyone else's could be a socket another user put where the mod looks.
#[cfg(unix)]
pub(crate) fn peer_user_ok(peer: u32, me: u32) -> bool {
    peer == me || peer == 0
}

/// The user a connected Unix socket's peer runs as.
#[cfg(unix)]
#[allow(unsafe_code)]
fn peer_uid(fd: std::os::fd::RawFd) -> std::io::Result<u32> {
    #[cfg(any(target_os = "linux", target_os = "android"))]
    {
        let mut cred = libc::ucred { pid: 0, uid: 0, gid: 0 };
        let mut len = std::mem::size_of::<libc::ucred>() as libc::socklen_t;
        // SAFETY: fd is a connected socket of ours for the call; cred and len are locals of the sizes passed.
        let r = unsafe {
            libc::getsockopt(fd, libc::SOL_SOCKET, libc::SO_PEERCRED, (&raw mut cred).cast(), &raw mut len)
        };
        if r != 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(cred.uid)
    }
    #[cfg(not(any(target_os = "linux", target_os = "android")))]
    {
        let (mut uid, mut gid) = (0, 0);
        // SAFETY: fd is a connected socket of ours for the call; uid and gid are locals.
        if unsafe { libc::getpeereid(fd, &raw mut uid, &raw mut gid) } != 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(uid)
    }
}

/// This process's user.
#[cfg(unix)]
#[allow(unsafe_code)]
fn my_uid() -> u32 {
    // SAFETY: getuid has no preconditions and cannot fail.
    unsafe { libc::getuid() }
}

#[cfg(unix)]
fn serve(ctx: &Ctx, url: &str, place: Place, until: Instant) -> (NetResult, String) {
    use std::io::{ErrorKind, Read, Write};
    use std::os::unix::net::UnixStream;

    use socket2::{Domain, SockAddr, Socket, Type};

    let Place::Unix(path) = place else {
        return refused(ctx, url, NetResult::Unavailable, format!("{url}: a pipe: endpoint is a Windows named pipe"));
    };
    let made = Socket::new(Domain::UNIX, Type::STREAM, None).and_then(|s| s.set_nonblocking(true).map(|()| s));
    let (Ok(s), Ok(addr)) = (made, SockAddr::unix(&path)) else {
        return refused(ctx, url, NetResult::Failed, "no socket (out of descriptors or memory)".into());
    };
    ctx.hold(s.try_clone().ok()); // (a stop shuts it down: a connect that waits ends now)
    // (a listener whose queue is full answers EAGAIN, and a Unix socket's connect is never left in progress: tried
    // again every 50 ms, within the timeout)
    loop {
        match s.connect(&addr) {
            Ok(()) => break,
            Err(e) if e.kind() == ErrorKind::WouldBlock => {
                if ctx.closing() {
                    let (r, why) = stop_result(ctx);
                    return refused(ctx, url, if r == NetResult::Ok { NetResult::Failed } else { r }, why);
                }
                if Instant::now() >= until {
                    return refused(ctx, url, NetResult::Timeout, format!("{url}: no answer in time"));
                }
                std::thread::sleep(Duration::from_millis(50));
            }
            Err(e) => {
                let what = if matches!(e.kind(), ErrorKind::NotFound | ErrorKind::ConnectionRefused) {
                    "nothing listens there".to_string()
                } else {
                    e.to_string()
                };
                return refused(ctx, url, NetResult::Failed, format!("{url}: {what}"));
            }
        }
    }
    // (the peer: this user's own program, or a system service's, never another user's)
    {
        use std::os::fd::AsRawFd;
        match peer_uid(s.as_raw_fd()) {
            Ok(uid) if peer_user_ok(uid, my_uid()) => {}
            Ok(uid) => {
                return refused(
                    ctx,
                    url,
                    NetResult::Refused,
                    format!("{url}: the program there runs as another user (uid {uid}), not this one or root"),
                );
            }
            Err(e) => return refused(ctx, url, NetResult::Failed, format!("{url}: its peer is not known ({e})")),
        }
    }
    let slice = Some(Duration::from_millis(100));
    let ready =
        s.set_nonblocking(false).and_then(|()| s.set_read_timeout(slice)).and_then(|()| s.set_write_timeout(slice));
    if ready.is_err() {
        return refused(ctx, url, NetResult::Failed, format!("{url}: the socket could not be set up"));
    }
    let mut u: UnixStream = s.into();
    ctx.send(opened(NetResult::Ok, 0, url, "", ""));
    let mut buf = vec![0u8; IPC_MESSAGE_MAX];
    loop {
        if ctx.closing() {
            return stop_result(ctx);
        }
        while let Some((_, d)) = ctx.pop() {
            let mut at = 0;
            while at < d.len() {
                match u.write(&d[at..]) {
                    Ok(n) if n > 0 => at += n,
                    Err(e)
                        if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut | ErrorKind::Interrupted) =>
                    {
                        if ctx.closing() {
                            return stop_result(ctx);
                        }
                    }
                    _ => {
                        if ctx.closing() {
                            return stop_result(ctx);
                        }
                        return (
                            NetResult::Failed,
                            format!("{url}: what the mod sent could not be written (the other end has gone)"),
                        );
                    }
                }
            }
        }
        let w = ctx.rate_wait(true);
        if w > 0 {
            std::thread::sleep(Duration::from_millis(w.min(50)));
            continue;
        }
        match u.read(&mut buf) {
            Ok(0) => {
                if ctx.closing() {
                    return stop_result(ctx);
                }
                return (NetResult::Ok, "closed by the other end".into());
            }
            Ok(n) => {
                ctx.rate_add(true, n);
                ctx.send(crate::wire::EngineMsg::Data { binary: true, data: buf[..n].to_vec() });
            }
            Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut | ErrorKind::Interrupted) => {}
            Err(e) => {
                if ctx.closing() {
                    return stop_result(ctx);
                }
                return (NetResult::Failed, format!("{url}: {e}"));
            }
        }
    }
}

#[cfg(windows)]
#[allow(unsafe_code)]
fn serve(ctx: &Ctx, url: &str, place: Place, until: Instant) -> (NetResult, String) {
    use std::io::{Read, Write};
    use std::os::windows::fs::OpenOptionsExt;
    use std::os::windows::io::AsRawHandle;

    use windows_sys::Win32::System::Pipes::PeekNamedPipe;

    const SECURITY_IDENTIFICATION: u32 = 1 << 16;
    const ERROR_FILE_NOT_FOUND: i32 = 2;
    const ERROR_BROKEN_PIPE: u32 = 109;
    const ERROR_PIPE_BUSY: i32 = 231;
    const ERROR_PIPE_NOT_CONNECTED: u32 = 233;

    let Place::Pipe(name) = place else {
        return refused(
            ctx,
            url,
            NetResult::Unavailable,
            format!("{url}: a unix: endpoint is not reached on Windows (its programs answer on pipe:)"),
        );
    };
    // (identification only: a program that made a pipe of this name cannot act as this process)
    let mut p = loop {
        match std::fs::OpenOptions::new().read(true).write(true).security_qos_flags(SECURITY_IDENTIFICATION).open(&name)
        {
            Ok(f) => break f,
            Err(e) => {
                let code = e.raw_os_error();
                if code == Some(ERROR_PIPE_BUSY) && Instant::now() < until && !ctx.closing() {
                    std::thread::sleep(Duration::from_millis(50));
                    continue;
                }
                let (r, what) = match code {
                    Some(ERROR_FILE_NOT_FOUND) => (NetResult::Failed, "nothing listens there"),
                    Some(ERROR_PIPE_BUSY) => (NetResult::Timeout, "no answer in time"),
                    _ => (NetResult::Failed, "it could not be opened"),
                };
                return refused(ctx, url, r, format!("{url}: {what}"));
            }
        }
    };
    ctx.send(opened(NetResult::Ok, 0, url, "", ""));
    let mut buf = vec![0u8; IPC_MESSAGE_MAX];
    loop {
        if ctx.closing() {
            return stop_result(ctx);
        }
        while let Some((_, d)) = ctx.pop() {
            if p.write_all(&d).is_err() {
                return (
                    NetResult::Failed,
                    format!("{url}: what the mod sent could not be written (the other end has gone)"),
                );
            }
        }
        let w = ctx.rate_wait(true);
        if w > 0 {
            std::thread::sleep(Duration::from_millis(w.min(50)));
            continue;
        }
        let mut avail: u32 = 0;
        // SAFETY: the handle is the open pipe's, alive for the call; the out pointers are a local's or null.
        let ok = unsafe {
            PeekNamedPipe(
                p.as_raw_handle(),
                std::ptr::null_mut(),
                0,
                std::ptr::null_mut(),
                &mut avail,
                std::ptr::null_mut(),
            )
        };
        if ok == 0 {
            let err = std::io::Error::last_os_error().raw_os_error().unwrap_or(0) as u32;
            if err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED {
                return (NetResult::Ok, "closed by the other end".into());
            }
            return (NetResult::Failed, format!("{url}: the pipe broke"));
        }
        if avail == 0 {
            ctx.wait_out(50); // (nothing to read: wait for a send, a close, or 50 ms)
            continue;
        }
        let k = (avail as usize).min(IPC_MESSAGE_MAX);
        match p.read(&mut buf[..k]) {
            Ok(0) => {}
            Ok(n) => {
                ctx.rate_add(true, n);
                ctx.send(crate::wire::EngineMsg::Data { binary: true, data: buf[..n].to_vec() });
            }
            Err(_) => return (NetResult::Failed, format!("{url}: the pipe broke")),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(unix)]
    #[test]
    fn a_unix_peer_is_this_user_or_root() {
        assert!(peer_user_ok(1000, 1000));
        assert!(peer_user_ok(0, 1000));
        assert!(!peer_user_ok(1001, 1000));
        assert!(peer_user_ok(0, 0));
        assert!(!peer_user_ok(65534, 0));
    }

    #[cfg(unix)]
    #[test]
    fn a_unix_peers_user_is_read() {
        use std::os::fd::AsRawFd;
        let (a, _b) = std::os::unix::net::UnixStream::pair().unwrap();
        assert_eq!(peer_uid(a.as_raw_fd()).unwrap(), my_uid());
    }
}
