//! The renderer's process on Windows (phase 6's groundwork; the renderer-process plan's 6.2 rung 1, 8.1, 8.4, 8.5):
//! the builder's half, as [`super`]'s Linux one, with Windows' objects. Unverified on real Windows: run under Wine
//! only, which has no integrity levels and ignores a restricted token (it says so in the log).
//!
//! - The guest window and the render arena: pagefile-backed sections made with `SEC_RESERVE` (512 GB, 64 GB), mapped
//!   by each child at their addresses with `MapViewOfFileEx`; a commit (`VirtualAlloc(MEM_COMMIT)` on a view) is the
//!   section's, seen by the other process. The renderer's arena handle is a duplicate with `FILE_MAP_READ` alone.
//! - The control arena: a committed section, its header written here.
//! - The transport's wake-ups ([`super::layout::SLOTS`] events a side and a door each, auto-reset, unnamed), inherited
//!   by both children; `LONGSHOT_RP_WAKE` names them (gpu/proc/rp_role.h).
//! - The control channel: two anonymous pipes, a message its length (u32, little-endian) then its text.
//! - The renderer: `<builder> renderer-role`, started suspended with a restricted token (the administrators group
//!   deny-only, no privilege but change-notify) at low integrity, in a job of its own (one process at most, killed
//!   when the builder's handle closes, no error box), a child-process policy that refuses any child, inheriting the
//!   handles above alone; its standard error relayed into the builder's (`render:` lines). The folders it writes are
//!   labelled low first ([`low_folders`]): the shader cache, its logs, the drivers' and NGX's caches.
//! - Supervision: a thread waits for the renderer's process; at its end the control arena is marked (every event set),
//!   its death notice read, and the game ended after [`super::GAME_GRACE`] (terminated). The game's end ends the
//!   renderer (`gone`, then terminated after [`super::RENDERER_GRACE`]).
//!
//! The renderer's `ready` says `window=1` when the window module (gpu/proc/rp_window_win.c) is in it; a role without
//! one (the tests' copy) is refused after the self-test and the game runs in-process, the reason logged.
#![allow(unsafe_code)]

use super::{ENV_ARENA, ENV_CHANNEL, ENV_CONTROL, ENV_GUEST, ENV_LIB, RendererEnd, Spec, layout};
use std::ffi::{OsStr, OsString};
use std::os::windows::ffi::OsStrExt;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle, RawHandle};
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};
use windows_sys::Win32::Foundation::{
    BOOL, DuplicateHandle, GetLastError, HANDLE, HANDLE_FLAG_INHERIT, INVALID_HANDLE_VALUE, LocalFree,
    SetHandleInformation,
};
use windows_sys::Win32::Security::Authorization::{
    ConvertStringSecurityDescriptorToSecurityDescriptorW, SDDL_REVISION_1, SE_FILE_OBJECT, SetNamedSecurityInfoW,
};
use windows_sys::Win32::Security::{
    ACL, CreateRestrictedToken, CreateWellKnownSid, DISABLE_MAX_PRIVILEGE, GetLengthSid, GetSecurityDescriptorSacl,
    LABEL_SECURITY_INFORMATION, PSECURITY_DESCRIPTOR, SID_AND_ATTRIBUTES, SetTokenInformation, TOKEN_ADJUST_DEFAULT,
    TOKEN_ASSIGN_PRIMARY, TOKEN_DUPLICATE, TOKEN_MANDATORY_LABEL, TOKEN_QUERY, TokenIntegrityLevel,
    WinBuiltinAdministratorsSid, WinLowLabelSid,
};
use windows_sys::Win32::Storage::FileSystem::{ReadFile, WriteFile};
use windows_sys::Win32::System::JobObjects::{
    AssignProcessToJobObject, CreateJobObjectW, JOB_OBJECT_LIMIT_ACTIVE_PROCESS,
    JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE,
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JobObjectExtendedLimitInformation, SetInformationJobObject,
};
use windows_sys::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryW};
use windows_sys::Win32::System::Memory::{
    CreateFileMappingW, FILE_MAP_READ, FILE_MAP_WRITE, MapViewOfFile, MapViewOfFileEx, PAGE_READWRITE, SEC_COMMIT,
    SEC_RESERVE, UnmapViewOfFile,
};
use windows_sys::Win32::System::Pipes::{CreatePipe, PeekNamedPipe};
use windows_sys::Win32::System::Threading::{
    CREATE_NO_WINDOW, CREATE_SUSPENDED, CREATE_UNICODE_ENVIRONMENT, CreateEventW, CreateProcessAsUserW,
    DeleteProcThreadAttributeList, EXTENDED_STARTUPINFO_PRESENT, GetCurrentProcess, GetExitCodeProcess, INFINITE,
    InitializeProcThreadAttributeList, LPPROC_THREAD_ATTRIBUTE_LIST, OpenProcess, OpenProcessToken,
    PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, PROCESS_INFORMATION,
    PROCESS_SYNCHRONIZE, PROCESS_TERMINATE, ResumeThread, STARTF_USESTDHANDLES, STARTUPINFOEXW, SetEvent,
    TerminateProcess, UpdateProcThreadAttribute, WaitForSingleObject,
};

/// `LONGSHOT_RP_WAKE` (rp_role.h `RP_ENV_WAKE`).
pub const ENV_WAKE: &str = "LONGSHOT_RP_WAKE";
/// `LONGSHOT_RP_PEER` (rp_role.h `RP_ENV_PEER`): the game's SYNCHRONIZE handle of the renderer.
pub const ENV_PEER: &str = "LONGSHOT_RP_PEER";
/// rp_role.h `RP_WAKE_COUNT`: both doors, then each side's slots.
pub const WAKE_COUNT: usize = 2 + 2 * layout::SLOTS as usize;

/// The renderer's pid while it runs.
static RENDERER: AtomicU32 = AtomicU32::new(0);
/// Its process handle while it runs (for [`Split::forward`]: terminated).
static RENDERER_HANDLE: AtomicUsize = AtomicUsize::new(0);

fn owned(h: HANDLE) -> std::io::Result<OwnedHandle> {
    if h.is_null() || h == INVALID_HANDLE_VALUE {
        return Err(std::io::Error::last_os_error());
    }
    // SAFETY: a new handle, owned here.
    Ok(unsafe { OwnedHandle::from_raw_handle(h as RawHandle) })
}

fn hex(h: RawHandle) -> String {
    format!("{:#x}", h as usize)
}

fn wide(s: &OsStr) -> Vec<u16> {
    s.encode_wide().chain([0]).collect()
}

fn set_inherit(h: RawHandle, on: bool) {
    // SAFETY: a handle the caller owns.
    unsafe { SetHandleInformation(h as HANDLE, HANDLE_FLAG_INHERIT, if on { HANDLE_FLAG_INHERIT } else { 0 }) };
}

/// A pagefile-backed section of `size` bytes: reserved (`SEC_RESERVE`, committed by the children on their views) or
/// committed whole.
fn section(size: u64, reserve: bool) -> std::io::Result<OwnedHandle> {
    let prot = PAGE_READWRITE | if reserve { SEC_RESERVE } else { SEC_COMMIT };
    // SAFETY: a new unnamed section of the system's paging file; the handle is owned at once.
    owned(unsafe {
        CreateFileMappingW(
            INVALID_HANDLE_VALUE,
            std::ptr::null(),
            prot,
            (size >> 32) as u32,
            size as u32,
            std::ptr::null(),
        )
    })
}

/// `h` again in this process, with `access` alone (FILE_MAP_READ: a view of it can only read).
fn duplicate(h: &OwnedHandle, access: u32) -> std::io::Result<OwnedHandle> {
    let mut out: HANDLE = std::ptr::null_mut();
    // SAFETY: our own handle into our own process; out is filled.
    let ok = unsafe {
        DuplicateHandle(GetCurrentProcess(), h.as_raw_handle() as HANDLE, GetCurrentProcess(), &mut out, access, 0, 0)
    };
    if ok == 0 {
        return Err(std::io::Error::last_os_error());
    }
    owned(out)
}

/// The control arena mapped in the builder: its header written; the wake events set at a death.
struct Control {
    view: usize,
    wake: Vec<OwnedHandle>,
}

impl Control {
    fn map(h: &OwnedHandle, wake: Vec<OwnedHandle>) -> std::io::Result<Control> {
        // SAFETY: a view of the whole committed section, unmapped in drop.
        let v = unsafe { MapViewOfFile(h.as_raw_handle() as HANDLE, FILE_MAP_WRITE, 0, 0, layout::SIZE as usize) };
        if v.Value.is_null() {
            return Err(std::io::Error::last_os_error());
        }
        let c = Control { view: v.Value as usize, wake };
        // SAFETY: the header's page, mapped above, written before any child exists.
        layout::init(unsafe { std::slice::from_raw_parts_mut(c.view as *mut u8, layout::PAGE as usize) });
        Ok(c)
    }

    /// rp_transport.c `rp_arena_mark_gone`: the flag, then every event of both sides set.
    fn mark_gone(&self, side: usize) {
        // SAFETY: an aligned u32 inside the view, read by the children atomically.
        let gone = unsafe { &*((self.view + layout::GONE_OFF + 4 * side) as *const std::sync::atomic::AtomicU32) };
        gone.store(1, Ordering::SeqCst);
        for e in &self.wake {
            // SAFETY: an event this value owns.
            unsafe { SetEvent(e.as_raw_handle() as HANDLE) };
        }
    }

    fn wake_text(&self) -> String {
        self.wake.iter().map(|e| hex(e.as_raw_handle())).collect::<Vec<_>>().join(",")
    }
}

impl Drop for Control {
    fn drop(&mut self) {
        // SAFETY: the view mapped in map.
        unsafe {
            UnmapViewOfFile(windows_sys::Win32::System::Memory::MEMORY_MAPPED_VIEW_ADDRESS {
                Value: self.view as *mut std::ffi::c_void,
            })
        };
    }
}

// ---- the channel: length-prefixed messages over a pipe ----

fn write_all(h: HANDLE, b: &[u8]) -> bool {
    let mut done = 0usize;
    while done < b.len() {
        let mut w = 0u32;
        // SAFETY: a pipe's write end; the slice lives across the call.
        let ok = unsafe { WriteFile(h, b[done..].as_ptr(), (b.len() - done) as u32, &mut w, std::ptr::null_mut()) };
        if ok == 0 || w == 0 {
            return false;
        }
        done += w as usize;
    }
    true
}

fn read_all(h: HANDLE, b: &mut [u8]) -> bool {
    let mut done = 0usize;
    while done < b.len() {
        let mut r = 0u32;
        // SAFETY: a pipe's read end; the buffer is ours.
        let ok = unsafe { ReadFile(h, b[done..].as_mut_ptr(), (b.len() - done) as u32, &mut r, std::ptr::null_mut()) };
        if ok == 0 || r == 0 {
            return false;
        }
        done += r as usize;
    }
    true
}

/// One message framed: its length (u32, little-endian), then its bytes.
#[must_use]
pub fn frame(msg: &str) -> Vec<u8> {
    let mut v = (msg.len() as u32).to_le_bytes().to_vec();
    v.extend_from_slice(msg.as_bytes());
    v
}

fn send(h: HANDLE, msg: &str) -> bool {
    write_all(h, &frame(msg))
}

/// One message, waited for at most `timeout` (None: not at all). `Ok(None)`: none came; `Err`: the channel ended.
fn recv(h: HANDLE, timeout: Option<Duration>) -> Result<Option<String>, ()> {
    let until = Instant::now() + timeout.unwrap_or_default();
    loop {
        let mut avail = 0u32;
        // SAFETY: a pipe's read end; only the count asked.
        if unsafe { PeekNamedPipe(h, std::ptr::null_mut(), 0, std::ptr::null_mut(), &mut avail, std::ptr::null_mut()) }
            == 0
        {
            return Err(());
        }
        if avail >= 4 {
            break;
        }
        if Instant::now() >= until {
            return Ok(None);
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    let mut len = [0u8; 4];
    if !read_all(h, &mut len) {
        return Err(());
    }
    let len = u32::from_le_bytes(len) as usize;
    if len > 4096 {
        return Err(()); // (the framing broken: the channel is done)
    }
    let mut buf = vec![0u8; len];
    if !read_all(h, &mut buf) {
        return Err(());
    }
    Ok(Some(String::from_utf8_lossy(&buf).into_owned()))
}

fn kind(m: &str) -> &str {
    m.lines().next().unwrap_or("")
}

fn value<'a>(m: &'a str, key: &str) -> Option<&'a str> {
    m.lines().skip(1).find_map(|l| l.strip_prefix(key).and_then(|r| r.strip_prefix('=')))
}

fn one_line(s: &str) -> String {
    s.replace(['\n', '\r'], " ")
}

fn pipe() -> std::io::Result<(OwnedHandle, OwnedHandle)> {
    let (mut r, mut w): (HANDLE, HANDLE) = (std::ptr::null_mut(), std::ptr::null_mut());
    // SAFETY: two handles for the system to fill.
    if unsafe { CreatePipe(&mut r, &mut w, std::ptr::null(), 0) } == 0 {
        return Err(std::io::Error::last_os_error());
    }
    Ok((owned(r)?, owned(w)?))
}

// ---- the renderer's box ----

/// The folders the renderer writes, which the builder labels low integrity before it starts: the shader cache
/// (`LONGSHOT_SHADER_CACHE`), the shader store, its logs, the game folder's `cache\`, and the drivers' and NGX's
/// caches under `%LOCALAPPDATA%` that exist.
///
/// NGX's `%ProgramData%` folder is neither relabelled nor served: outside an AppContainer `SHGetKnownFolderPath`
/// answers a low-integrity process as any other (the refusal `LONGSHOT_SANDBOX_PROGRAMDATA` works around, #3086, is the
/// container's), and reading up is allowed at low integrity, so NGX finds its models there. Its writes are not ours to
/// grant: the models there are updated by NVIDIA's own service, NGX's log lines come through gpu/vk/vk_dlss.cpp's
/// callback (no log files), and its data path (the game folder's `ngx\`) stays unwritable as in the game's box, since
/// that folder holds the DLSS runtime the renderer loads. Whether NGX's create needs to write anywhere else at low
/// integrity is for a real NVIDIA PC.
#[must_use]
pub fn low_folders(spec: &Spec, local_appdata: Option<&std::path::Path>) -> Vec<std::path::PathBuf> {
    let mut v = Vec::new();
    v.extend(spec.cache_dir.clone());
    v.push(spec.log_dir.clone());
    v.push(spec.game_dir.join("cache"));
    let store = spec.env.iter().find(|(k, _)| k.eq_ignore_ascii_case("LONGSHOT_SHADER_STORE")).map(|(_, v)| v.clone());
    match store {
        Some(s) if s != "0" && !s.is_empty() => v.push(s.into()),
        Some(_) => {}
        None => v.extend(local_appdata.map(|l| l.join("Longshot").join("shaders"))),
    }
    if let Some(l) = local_appdata {
        for d in [
            &["NVIDIA", "DXCache"][..],
            &["NVIDIA", "GLCache"],
            &["NVIDIA Corporation", "NV_Cache"],
            &["AMD", "VkCache"],
            &["AMD", "DxcCache"],
            &["AMD", "DxCache"],
            &["Intel", "ShaderCache"],
            &["D3DSCache"],
        ] {
            let p = d.iter().fold(l.to_path_buf(), |p, s| p.join(s));
            if p.is_dir() {
                v.push(p);
            }
        }
    }
    v
}

/// `dir` (made when missing) and all below it labelled low integrity, no write up (`S:(ML;OICI;NW;;;LW)`): a
/// low-integrity process may write there. Why not, when it failed.
fn label_low(dir: &std::path::Path) -> Result<(), String> {
    let _ = std::fs::create_dir_all(dir);
    let sddl = wide(OsStr::new("S:(ML;OICI;NW;;;LW)"));
    let mut sd: PSECURITY_DESCRIPTOR = std::ptr::null_mut();
    // SAFETY: a NUL-ended SDDL; sd is LocalFree'd below.
    if unsafe {
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.as_ptr(),
            SDDL_REVISION_1,
            &mut sd,
            std::ptr::null_mut(),
        )
    } == 0
    {
        return Err(format!("the label could not be made (error {})", unsafe { GetLastError() }));
    }
    let (mut present, mut defaulted): (BOOL, BOOL) = (0, 0);
    let mut sacl: *mut ACL = std::ptr::null_mut();
    // SAFETY: the descriptor made above.
    let got = unsafe { GetSecurityDescriptorSacl(sd, &mut present, &mut sacl, &mut defaulted) } != 0;
    let path = wide(dir.as_os_str());
    // SAFETY: a NUL-ended path and the SACL inside sd, which lives across the call.
    let err = if got && present != 0 {
        unsafe {
            SetNamedSecurityInfoW(
                path.as_ptr(),
                SE_FILE_OBJECT,
                LABEL_SECURITY_INFORMATION,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                std::ptr::null(),
                sacl,
            )
        }
    } else {
        1
    };
    // SAFETY: allocated by the conversion above.
    unsafe { LocalFree(sd) };
    if err == 0 { Ok(()) } else { Err(format!("error {err}")) }
}

/// A SID of a well-known kind, in a buffer that holds it.
fn well_known(kind: i32) -> Option<Vec<u8>> {
    let mut buf = vec![0u8; 68]; // (SECURITY_MAX_SID_SIZE)
    let mut n = buf.len() as u32;
    // SAFETY: a buffer of n bytes for the SID.
    let ok = unsafe { CreateWellKnownSid(kind, std::ptr::null_mut(), buf.as_mut_ptr().cast(), &mut n) } != 0;
    ok.then(|| {
        buf.truncate(n as usize);
        buf
    })
}

/// The headset's OpenXR runtime the renderer is to reach, when the Headset row is on (the game's settings file,
/// [`Spec::settings`]) and a runtime is active (`HKLM\SOFTWARE\Khronos\OpenXR\1` `ActiveRuntime`, as the OpenXR
/// loader finds it): its manifest and the library it names. `None` otherwise, said in `notes` when the row is on.
///
/// The runtimes' clients (SteamVR's `vrclient_x64.dll`, Meta's `LibOVRRT`, Windows Mixed Reality's, Virtual Desktop's,
/// Pimax's) reach their services through named shared memory, events, mutexes and pipes that the service makes at
/// medium integrity: a low-integrity process may not open them for writing (no write up), so at low integrity every
/// runtime looks absent. With a runtime active the renderer keeps its restricted token and its job, at medium integrity
/// (Chrome runs its XR device process unsandboxed on Windows for the same reason).
#[must_use]
pub fn headset_runtime(spec: &Spec, notes: &mut Vec<String>) -> Option<(std::path::PathBuf, String)> {
    let prepare = spec.env.iter().any(|(k, v)| k.eq_ignore_ascii_case("LONGSHOT_PREPARE_ONLY") && v != "0");
    if !crate::addons::headset_asked(spec.settings.as_deref(), prepare) {
        return None;
    }
    let (values, _) = crate::sys::machine_registry(r"SOFTWARE\Khronos\OpenXR\1");
    let Some(manifest) = values.into_iter().find(|(k, _)| k.eq_ignore_ascii_case("ActiveRuntime")).map(|(_, v)| v)
    else {
        notes.push(
            "render: Headset: no active OpenXR runtime (HKLM\\SOFTWARE\\Khronos\\OpenXR\\1): nothing given".into(),
        );
        return None;
    };
    let manifest = std::path::PathBuf::from(manifest.trim());
    let text = crate::addons::read_limited(&manifest).map(|t| String::from_utf8_lossy(&t).into_owned());
    let Some(lib) = text.as_deref().and_then(crate::addons::xr_library) else {
        notes.push(format!(
            "render: Headset: {} is not an OpenXR runtime's manifest: nothing given",
            manifest.display()
        ));
        return None;
    };
    Some((manifest, lib))
}

/// The renderer's token: this process's, restricted (the administrators deny-only; every privilege but change-notify
/// dropped) and set to low integrity, or left at medium with `low` false (a headset's runtime, [`headset_runtime`]).
/// Notes on what could not be done.
fn renderer_token(notes: &mut Vec<String>, low: bool) -> std::io::Result<OwnedHandle> {
    let mut tok: HANDLE = std::ptr::null_mut();
    // SAFETY: our own process's token, owned below.
    if unsafe {
        OpenProcessToken(
            GetCurrentProcess(),
            TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
            &mut tok,
        )
    } == 0
    {
        return Err(std::io::Error::last_os_error());
    }
    let tok = owned(tok)?;
    let admins =
        well_known(WinBuiltinAdministratorsSid).ok_or_else(|| std::io::Error::other("no administrators' SID"))?;
    let disable = [SID_AND_ATTRIBUTES { Sid: admins.as_ptr() as *mut _, Attributes: 0 }];
    let mut restricted: HANDLE = std::ptr::null_mut();
    // SAFETY: the token above; one SID made deny-only; the new token is owned below.
    if unsafe {
        CreateRestrictedToken(
            tok.as_raw_handle() as HANDLE,
            DISABLE_MAX_PRIVILEGE,
            1,
            disable.as_ptr(),
            0,
            std::ptr::null(),
            0,
            std::ptr::null(),
            &mut restricted,
        )
    } == 0
    {
        return Err(std::io::Error::last_os_error());
    }
    let restricted = owned(restricted)?;
    if !low {
        return Ok(restricted);
    }
    let low = well_known(WinLowLabelSid).ok_or_else(|| std::io::Error::other("no low label SID"))?;
    let tml = TOKEN_MANDATORY_LABEL {
        Label: SID_AND_ATTRIBUTES { Sid: low.as_ptr() as *mut _, Attributes: 0x20 /* SE_GROUP_INTEGRITY */ },
    };
    // SAFETY: the label structure and its SID live across the call.
    let size = std::mem::size_of::<TOKEN_MANDATORY_LABEL>() as u32 + unsafe { GetLengthSid(low.as_ptr() as *mut _) };
    // SAFETY: as above.
    if unsafe {
        SetTokenInformation(
            restricted.as_raw_handle() as HANDLE,
            TokenIntegrityLevel,
            std::ptr::from_ref(&tml).cast(),
            size,
        )
    } == 0
    {
        return Err(std::io::Error::last_os_error());
    }
    if under_wine() {
        notes.push("render: under Wine: no integrity levels and no restricted tokens are enforced".into());
    }
    Ok(restricted)
}

fn under_wine() -> bool {
    let ntdll = wide(OsStr::new("ntdll.dll"));
    // SAFETY: ntdll is always loaded; a lookup by name only.
    unsafe {
        let m = LoadLibraryW(ntdll.as_ptr());
        !m.is_null() && GetProcAddress(m, c"wine_get_version".as_ptr().cast()).is_some()
    }
}

/// A pipe's read end copied into the builder's standard error (`err`) or output, on a thread of its own.
fn relay(from: OwnedHandle, err: bool) -> std::io::Result<()> {
    std::thread::Builder::new()
        .name(if err { "renderer-stderr" } else { "renderer-stdout" }.into())
        .spawn(move || {
            use std::io::{Read, Write};
            let mut f = std::fs::File::from(from);
            let mut buf = [0u8; 4096];
            while let Ok(n) = f.read(&mut buf) {
                if n == 0 {
                    break;
                }
                let _ = if err {
                    std::io::stderr().write_all(&buf[..n])
                } else {
                    let mut o = std::io::stdout();
                    o.write_all(&buf[..n]).and_then(|()| o.flush())
                };
            }
        })
        .map(|_| ())
}

/// The start message's clock_base: QueryPerformanceCounter's now in nanoseconds (the game's and the renderer's clock,
/// host/hos_time's on Windows), as Linux's is CLOCK_MONOTONIC's.
fn clock_ns() -> u64 {
    let (mut c, mut f) = (0i64, 0i64);
    // SAFETY: two integers for the system to fill.
    unsafe {
        windows_sys::Win32::System::Performance::QueryPerformanceCounter(&mut c);
        windows_sys::Win32::System::Performance::QueryPerformanceFrequency(&mut f);
    }
    if f <= 0 { 0 } else { (c as u128 * 1_000_000_000 / f as u128) as u64 }
}

/// The CPUs the builder may run on (its process's affinity), which its children inherit.
fn allowed_cpus() -> Vec<usize> {
    let (mut mine, mut sys) = (0usize, 0usize);
    // SAFETY: two masks for the system to fill.
    if unsafe {
        windows_sys::Win32::System::Threading::GetProcessAffinityMask(GetCurrentProcess(), &mut mine, &mut sys)
    } == 0
    {
        return Vec::new();
    }
    (0..usize::BITS as usize).filter(|&c| mine >> c & 1 == 1).collect()
}

/// The renderer job's memory limit: the PC's physical memory. Not a budget (the drivers' own commit for a big game is
/// several GB and differs by vendor): a renderer taken over or leaking is stopped before it takes the whole PC's commit.
/// None when Windows can't say.
#[must_use]
pub fn job_memory_limit() -> Option<u64> {
    use windows_sys::Win32::System::SystemInformation::{GlobalMemoryStatusEx, MEMORYSTATUSEX};
    // SAFETY: plain data, its size set as the call requires.
    let mut m =
        MEMORYSTATUSEX { dwLength: std::mem::size_of::<MEMORYSTATUSEX>() as u32, ..unsafe { std::mem::zeroed() } };
    // SAFETY: as above.
    (unsafe { GlobalMemoryStatusEx(&mut m) } != 0 && m.ullTotalPhys >= 1 << 30).then_some(m.ullTotalPhys)
}

/// The renderer's job: one process at most, killed when the builder's handle closes, no error box, its committed
/// memory at most [`job_memory_limit`].
fn renderer_job() -> std::io::Result<OwnedHandle> {
    // SAFETY: a new unnamed job, owned at once.
    let job = owned(unsafe { CreateJobObjectW(std::ptr::null(), std::ptr::null()) })?;
    // SAFETY: plain data, valid zeroed.
    let mut info: JOBOBJECT_EXTENDED_LIMIT_INFORMATION = unsafe { std::mem::zeroed() };
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        | JOB_OBJECT_LIMIT_ACTIVE_PROCESS
        | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    info.BasicLimitInformation.ActiveProcessLimit = 1;
    if let Some(limit) = job_memory_limit() {
        info.BasicLimitInformation.LimitFlags |=
            windows_sys::Win32::System::JobObjects::JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        info.ProcessMemoryLimit = limit as usize;
    }
    // SAFETY: the job above; the structure lives across the call.
    if unsafe {
        SetInformationJobObject(
            job.as_raw_handle() as HANDLE,
            JobObjectExtendedLimitInformation,
            std::ptr::from_ref(&info).cast(),
            std::mem::size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32,
        )
    } == 0
    {
        return Err(std::io::Error::last_os_error());
    }
    Ok(job)
}

/// The environment block: the builder's, the spec's over it, then `set`, sorted as Windows wants it.
fn env_block(spec_env: &[(OsString, OsString)], set: &[(&str, String)]) -> Vec<u16> {
    let mut all: Vec<(OsString, OsString)> = std::env::vars_os().collect();
    let mut put = |k: OsString, v: OsString| {
        let up = k.to_string_lossy().to_uppercase();
        all.retain(|(a, _)| a.to_string_lossy().to_uppercase() != up);
        all.push((k, v));
    };
    for (k, v) in spec_env {
        put(k.clone(), v.clone());
    }
    for (k, v) in set {
        put(OsString::from(k), OsString::from(v));
    }
    all.sort_by_key(|(k, _)| k.to_string_lossy().to_uppercase());
    let mut out = Vec::new();
    for (k, v) in all {
        out.extend(k.encode_wide());
        out.push(u16::from(b'='));
        out.extend(v.encode_wide());
        out.push(0);
    }
    out.push(0);
    out
}

struct Started {
    process: OwnedHandle,
    pid: u32,
    job: OwnedHandle,
}

/// The renderer started suspended with `token`, inheriting `pass` alone (each made inheritable for the call), put in
/// its job, then let go.
fn start_renderer(
    exe: &std::path::Path,
    cwd: &std::path::Path,
    env: &[u16],
    std_out: RawHandle,
    std_err: RawHandle,
    pass: &[RawHandle],
    token: &OwnedHandle,
) -> std::io::Result<Started> {
    let job = renderer_job()?;
    let mut line = String::new();
    crate::sandbox_windows::quote_arg(&exe.to_string_lossy(), &mut line);
    line.push(' ');
    line.push_str(super::ROLE_ARG);
    let mut pass: Vec<RawHandle> = pass.to_vec();
    pass.push(std_out);
    pass.push(std_err);
    for &h in &pass {
        set_inherit(h, true);
    }
    let mut bytes = 0usize;
    // SAFETY: the size query.
    unsafe { InitializeProcThreadAttributeList(std::ptr::null_mut(), 2, 0, &mut bytes) };
    let mut list_buf = vec![0u8; bytes];
    let list = list_buf.as_mut_ptr() as LPPROC_THREAD_ATTRIBUTE_LIST;
    // SAFETY: a buffer of the size asked.
    if unsafe { InitializeProcThreadAttributeList(list, 2, 0, &mut bytes) } == 0 {
        return Err(std::io::Error::last_os_error());
    }
    let policy: u32 = 1; // PROCESS_CREATION_CHILD_PROCESS_RESTRICTED
    // SAFETY: each value lives until DeleteProcThreadAttributeList, after CreateProcessAsUserW.
    let ok = unsafe {
        UpdateProcThreadAttribute(
            list,
            0,
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST as usize,
            pass.as_ptr().cast(),
            pass.len() * std::mem::size_of::<HANDLE>(),
            std::ptr::null_mut(),
            std::ptr::null(),
        ) != 0
            && UpdateProcThreadAttribute(
                list,
                0,
                PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY as usize,
                std::ptr::from_ref(&policy).cast(),
                std::mem::size_of::<u32>(),
                std::ptr::null_mut(),
                std::ptr::null(),
            ) != 0
    };
    // SAFETY: plain data, valid zeroed.
    let mut si: STARTUPINFOEXW = unsafe { std::mem::zeroed() };
    si.StartupInfo.cb = std::mem::size_of::<STARTUPINFOEXW>() as u32;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = std::ptr::null_mut();
    si.StartupInfo.hStdOutput = std_out as HANDLE;
    si.StartupInfo.hStdError = std_err as HANDLE;
    si.lpAttributeList = list;
    let program = wide(exe.as_os_str());
    let mut line = wide(OsStr::new(&line));
    let cwd = wide(cwd.as_os_str());
    // SAFETY: plain data, filled by the call.
    let mut pi: PROCESS_INFORMATION = unsafe { std::mem::zeroed() };
    // SAFETY: every pointer is to a NUL-ended string or a structure living across the call.
    let started = ok
        && unsafe {
            CreateProcessAsUserW(
                token.as_raw_handle() as HANDLE,
                program.as_ptr(),
                line.as_mut_ptr(),
                std::ptr::null(),
                std::ptr::null(),
                1,
                EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                env.as_ptr().cast(),
                cwd.as_ptr(),
                &si.StartupInfo,
                &mut pi,
            )
        } != 0;
    let err = std::io::Error::last_os_error();
    for &h in &pass {
        set_inherit(h, false);
    }
    // SAFETY: the list initialised above.
    unsafe { DeleteProcThreadAttributeList(list) };
    if !started {
        return Err(err);
    }
    let process = owned(pi.hProcess)?;
    let thread = owned(pi.hThread)?;
    // SAFETY: the job and the suspended process, both open.
    if unsafe { AssignProcessToJobObject(job.as_raw_handle() as HANDLE, process.as_raw_handle() as HANDLE) } == 0 {
        let e = std::io::Error::last_os_error();
        // SAFETY: our suspended child, never run.
        unsafe { TerminateProcess(process.as_raw_handle() as HANDLE, 1) };
        return Err(std::io::Error::other(format!("not put in its job ({e})")));
    }
    // SAFETY: its first thread, made suspended.
    unsafe { ResumeThread(thread.as_raw_handle() as HANDLE) };
    Ok(Started { process, pid: pi.dwProcessId, job })
}

/// The waiter's shared state.
struct Watch {
    /// The game's process handle (raw) once started, 0 before, usize::MAX once it ended.
    game: AtomicUsize,
    ended: Mutex<Option<(Option<std::process::ExitStatus>, bool)>>,
    cv: Condvar,
    game_done: AtomicBool,
}

/// The renderer process running, ready: the split's handles and its waiter.
pub struct Split {
    pid: u32,
    process: Arc<OwnedHandle>,
    _job: OwnedHandle,
    to_renderer: OwnedHandle,
    from_renderer: Arc<OwnedHandle>,
    guest: OwnedHandle,
    arena: OwnedHandle,
    control_h: OwnedHandle,
    control: Arc<Control>,
    peer: OwnedHandle,
    watch: Arc<Watch>,
    waiter: Option<std::thread::JoinHandle<()>>,
    game: Option<OwnedHandle>,
    block: Option<Arc<crate::crash_block::Block>>,
    /// What the self-test found (host).
    pub import: String,
    /// The GPU's name.
    pub device: String,
    started: i64,
    fatal: Arc<Mutex<Option<String>>>,
}

// SAFETY: the handles are owned values; the raw ones inside Watch are only copied integers.
unsafe impl Send for Split {}

impl Split {
    /// The renderer role started and its `ready` waited for.
    ///
    /// # Errors
    ///
    /// Why the split is off for this run: the role is ended by then.
    pub fn start(spec: &Spec) -> Result<Split, String> {
        if !spec.lib.is_file() {
            return Err(format!("no {} at {}", super::LIB_NAME, spec.lib.display()));
        }
        let exe = super::role_exe().map_err(|e| format!("the builder's own program is not found ({e})"))?;
        let guest = section(super::GUEST_SIZE, true)
            .map_err(|e| format!("the guest window's section could not be made ({e})"))?;
        let arena = section(super::ARENA_SIZE, true)
            .map_err(|e| format!("the render arena's section could not be made ({e})"))?;
        let arena_ro = duplicate(&arena, FILE_MAP_READ)
            .map_err(|e| format!("the render arena could not be given read-only ({e})"))?;
        let control_h =
            section(layout::SIZE, false).map_err(|e| format!("the control arena's section could not be made ({e})"))?;
        let mut wake = Vec::with_capacity(WAKE_COUNT);
        for _ in 0..WAKE_COUNT {
            // SAFETY: a new unnamed auto-reset event, owned at once.
            wake.push(
                owned(unsafe { CreateEventW(std::ptr::null(), 0, 0, std::ptr::null()) })
                    .map_err(|e| format!("the wake-up events could not be made ({e})"))?,
            );
        }
        let control = Arc::new(Control::map(&control_h, wake).map_err(|e| format!("the control arena ({e})"))?);
        let (their_rd, our_wr) = pipe().map_err(|e| format!("no control channel ({e})"))?;
        let (our_rd, their_wr) = pipe().map_err(|e| format!("no control channel ({e})"))?;
        let (err_rd, err_wr) = pipe().map_err(|e| format!("no pipe for the renderer's errors ({e})"))?;
        // (its standard output: the launcher's startup stream, game_ready when the window is shown, host/launcher_startup.h)
        let (out_rd, out_wr) = pipe().map_err(|e| format!("no pipe for the renderer's output ({e})"))?;
        let block = crate::crash_block::Block::new()
            .map_err(|e| tracing::info!("render: no crash block for the renderer ({e}): a crash is not recorded"))
            .ok()
            .map(Arc::new);

        let mut notes = Vec::new();
        let headset = if spec.confine { headset_runtime(spec, &mut notes) } else { None };
        if let Some((manifest, lib)) = &headset {
            notes.push(format!(
                "render: Headset: the active OpenXR runtime ({lib}, {}) is reached from medium integrity: the renderer \
                 keeps its restricted token and its job, not low integrity (docs/dev/reference/sandbox.md, a headset)",
                manifest.display()
            ));
        }
        let token = if spec.confine {
            Some(
                renderer_token(&mut notes, headset.is_none())
                    .map_err(|e| format!("the renderer's restricted token ({e})"))?,
            )
        } else {
            tracing::info!(
                "render: HOS_SANDBOX=0: the renderer process runs at the builder's own level (no low token)"
            );
            None
        };
        if spec.confine {
            let la = std::env::var_os("LOCALAPPDATA").map(std::path::PathBuf::from);
            for d in low_folders(spec, la.as_deref()) {
                match label_low(&d) {
                    Ok(()) => {
                        notes.push(format!("render: {} labelled low integrity (the renderer writes it)", d.display()))
                    }
                    Err(e) => notes.push(format!(
                        "render: {} could not be labelled low ({e}): the renderer cannot write it",
                        d.display()
                    )),
                }
            }
        }
        for n in &notes {
            tracing::info!("{n}");
        }

        let channel = format!("{},{}", hex(their_rd.as_raw_handle()), hex(their_wr.as_raw_handle()));
        let mut set = vec![
            (ENV_CHANNEL, channel),
            (ENV_GUEST, hex(guest.as_raw_handle())),
            (ENV_ARENA, hex(arena_ro.as_raw_handle())),
            (ENV_CONTROL, hex(control_h.as_raw_handle())),
            (ENV_WAKE, control.wake_text()),
            (ENV_LIB, spec.lib.to_string_lossy().into_owned()),
        ];
        if let Some(b) = &block {
            set.push((crate::crash_block::ENV, b.env_value()));
        }
        let env = env_block(&spec.env, &set);
        let mut pass = vec![
            their_rd.as_raw_handle(),
            their_wr.as_raw_handle(),
            guest.as_raw_handle(),
            arena_ro.as_raw_handle(),
            control_h.as_raw_handle(),
        ];
        pass.extend(control.wake.iter().map(AsRawHandle::as_raw_handle));
        pass.extend(block.iter().flat_map(|b| b.handles()));
        let own_token;
        let token_ref = match &token {
            Some(t) => t,
            None => {
                let mut t: HANDLE = std::ptr::null_mut();
                // SAFETY: our own token, owned below.
                if unsafe {
                    OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY, &mut t)
                } == 0
                {
                    return Err(format!("the builder's token ({})", std::io::Error::last_os_error()));
                }
                own_token = owned(t).map_err(|e| e.to_string())?;
                &own_token
            }
        };
        let s = start_renderer(
            &exe,
            &spec.game_dir,
            &env,
            out_wr.as_raw_handle(),
            err_wr.as_raw_handle(),
            &pass,
            token_ref,
        )
        .map_err(|e| format!("the renderer process did not start ({e})"))?;
        drop((their_rd, their_wr, arena_ro, err_wr, out_wr));
        // (its standard error into the builder's: `render:` lines, which the game's log tees; its output into the
        // builder's, where the launcher reads the startup stream)
        relay(err_rd, true).map_err(|e| format!("no thread for the renderer's errors ({e})"))?;
        relay(out_rd, false).map_err(|e| format!("no thread for the renderer's output ({e})"))?;
        if let Some(b) = &block {
            b.uninherit();
            if let Ok(p) = s.process.try_clone() {
                b.watch(p, s.pid, false, spec.game_dir.clone());
            }
        }
        // (the game's SYNCHRONIZE handle of the renderer, for its transport's waits)
        let peer = duplicate(&s.process, PROCESS_SYNCHRONIZE).map_err(|e| format!("the renderer's handle ({e})"))?;
        RENDERER.store(s.pid, Ordering::SeqCst);
        RENDERER_HANDLE.store(s.process.as_raw_handle() as usize, Ordering::SeqCst);
        let process = Arc::new(s.process);
        let from_renderer = Arc::new(our_rd);
        let watch = Arc::new(Watch {
            game: AtomicUsize::new(0),
            ended: Mutex::new(None),
            cv: Condvar::new(),
            game_done: AtomicBool::new(false),
        });
        let fatal = Arc::new(Mutex::new(None));
        let (w, p, ctl, fat, rd) =
            (watch.clone(), process.clone(), control.clone(), fatal.clone(), from_renderer.clone());
        let waiter = std::thread::Builder::new()
            .name("renderer-wait".into())
            .spawn(move || {
                // SAFETY: the renderer's process handle, open while `p` lives.
                unsafe { WaitForSingleObject(p.as_raw_handle() as HANDLE, INFINITE) };
                let mut code = 1u32;
                // SAFETY: as above.
                let status = (unsafe { GetExitCodeProcess(p.as_raw_handle() as HANDLE, &mut code) } != 0).then(|| {
                    use std::os::windows::process::ExitStatusExt;
                    std::process::ExitStatus::from_raw(code)
                });
                RENDERER.store(0, Ordering::SeqCst);
                RENDERER_HANDLE.store(0, Ordering::SeqCst);
                ctl.mark_gone(layout::SIDE_RENDER);
                if fat.lock().unwrap_or_else(std::sync::PoisonError::into_inner).is_none() {
                    while let Ok(Some(m)) = recv(rd.as_raw_handle() as HANDLE, None) {
                        if kind(&m) == "fatal" {
                            *fat.lock().unwrap_or_else(std::sync::PoisonError::into_inner) =
                                Some(value(&m, "why").unwrap_or("").to_owned());
                        }
                    }
                }
                let first = !w.game_done.load(Ordering::SeqCst);
                *w.ended.lock().unwrap_or_else(std::sync::PoisonError::into_inner) = Some((status, first));
                w.cv.notify_all();
                let game = w.game.load(Ordering::SeqCst);
                if first && game != 0 && game != usize::MAX {
                    let why = fat.lock().unwrap_or_else(std::sync::PoisonError::into_inner).clone();
                    tracing::warn!(
                        "render: the renderer process ended during the run ({}{}): the game ends",
                        status.map_or_else(|| "not waited for".to_owned(), |s| s.to_string()),
                        why.map(|w| format!("; {w}")).unwrap_or_default()
                    );
                    end_game(&w, game);
                }
            })
            .map_err(|e| format!("no thread for the renderer ({e})"))?;
        let mut split = Split {
            pid: s.pid,
            process,
            _job: s.job,
            to_renderer: our_wr,
            from_renderer,
            guest,
            arena,
            control_h,
            control,
            peer,
            watch,
            waiter: Some(waiter),
            game: None,
            block,
            import: String::new(),
            device: String::new(),
            started: std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map_or(0, |d| d.as_secs() as i64),
            fatal,
        };
        match split.handshake(spec) {
            Ok(()) => Ok(split),
            Err(why) => {
                split.kill_now();
                Err(why)
            }
        }
    }

    fn handshake(&mut self, spec: &Spec) -> Result<(), String> {
        let deadline = Instant::now() + super::READY_TIMEOUT;
        let rd = self.from_renderer.as_raw_handle() as HANDLE;
        let next = |what: &str| -> Result<String, String> {
            loop {
                let left = deadline.saturating_duration_since(Instant::now());
                if left.is_zero() {
                    return Err(format!(
                        "the renderer process did not answer {what} within {} s",
                        super::READY_TIMEOUT.as_secs()
                    ));
                }
                match recv(rd, Some(left.min(Duration::from_millis(100)))) {
                    Ok(Some(m)) => return Ok(m),
                    Ok(None) => {
                        if let Some((s, _)) =
                            self.watch.ended.lock().unwrap_or_else(std::sync::PoisonError::into_inner).as_ref()
                        {
                            return Err(format!(
                                "the renderer process ended before {what} ({})",
                                s.map_or_else(|| "?".into(), |s| s.to_string())
                            ));
                        }
                    }
                    Err(()) => return Err(format!("the renderer process closed its channel before {what}")),
                }
            }
        };
        let hello = next("hello")?;
        if kind(&hello) == "refuse" {
            return Err(format!("the renderer process refused: {}", value(&hello, "why").unwrap_or("")));
        }
        if kind(&hello) != "hello" {
            return Err(format!("the renderer process said {:?} for hello", kind(&hello)));
        }
        if value(&hello, "role").and_then(|v| v.parse::<u32>().ok()) != Some(super::ROLE_VERSION) {
            return Err("the renderer process is another version's (its role)".into());
        }
        let ours = format!("{:x}", layout::hash());
        if value(&hello, "layout") != Some(ours.as_str()) {
            return Err(format!(
                "the renderer process's control arena layout {} is not the builder's {ours}",
                value(&hello, "layout").unwrap_or("?")
            ));
        }
        let lang = std::env::var("LANG").unwrap_or_default();
        let start = format!(
            "start\ngame_dir={}\ncache_dir={}\nlog_dir={}\nversion={}\nclock_base={}\ncpus={}\nlanguage={}\n",
            one_line(&spec.game_dir.to_string_lossy()),
            one_line(&spec.cache_dir.as_deref().map(|p| p.to_string_lossy()).unwrap_or_default()),
            one_line(&spec.log_dir.to_string_lossy()),
            env!("CARGO_PKG_VERSION"),
            clock_ns(),
            super::cpu_ranges(&allowed_cpus()),
            one_line(&lang),
        );
        if !send(self.to_renderer.as_raw_handle() as HANDLE, &start) {
            return Err("the start message could not be sent".into());
        }
        let ready = next("ready")?;
        match kind(&ready) {
            "ready" => {
                let import = value(&ready, "import").unwrap_or("").to_owned();
                if import != "host" {
                    return Err(format!("the renderer process has no import of the guest memory ({import:?})"));
                }
                self.import = import;
                self.device = value(&ready, "device").unwrap_or("").to_owned();
                tracing::info!(
                    "render: the renderer process {} is ready on {} (guest memory as host pointers of the section)",
                    self.pid,
                    self.device
                );
                // (a role without a window module: the tests' alone, super::accept_no_window)
                if value(&ready, "window") != Some("1") && !super::no_window_ok() {
                    return Err(
                        "the renderer process has no window module (the game would keep its own window, which \
                                a split game refuses)"
                            .into(),
                    );
                }
                Ok(())
            }
            "refuse" => Err(format!("the renderer process refused: {}", value(&ready, "why").unwrap_or(""))),
            "fatal" => Err(format!("the renderer process ended itself: {}", value(&ready, "why").unwrap_or(""))),
            k => Err(format!("the renderer process said {k:?} for ready")),
        }
    }

    /// The game's command given the split's handles, each inheritable (an unconfined start inherits them; the
    /// confined one lists them, crate::sandbox_windows reads [`Split::handles_of`]).
    pub fn pass(&self, cmd: &mut std::process::Command) {
        cmd.env(ENV_GUEST, hex(self.guest.as_raw_handle()))
            .env(ENV_ARENA, hex(self.arena.as_raw_handle()))
            .env(ENV_CONTROL, hex(self.control_h.as_raw_handle()))
            .env(ENV_WAKE, self.control.wake_text())
            .env(ENV_PEER, hex(self.peer.as_raw_handle()));
        for h in self.own_handles() {
            set_inherit(h, true);
        }
    }

    fn own_handles(&self) -> Vec<RawHandle> {
        let mut v = vec![
            self.guest.as_raw_handle(),
            self.arena.as_raw_handle(),
            self.control_h.as_raw_handle(),
            self.peer.as_raw_handle(),
        ];
        v.extend(self.control.wake.iter().map(AsRawHandle::as_raw_handle));
        v
    }

    /// The game started (`pid`): the split's handles not inheritable again, the renderer told with a SYNCHRONIZE
    /// handle of the game duplicated into it.
    pub fn game_started(&mut self, pid: u32) {
        for h in self.own_handles() {
            set_inherit(h, false);
        }
        // SAFETY: our own child's pid; the handle is owned at once.
        let game = owned(unsafe { OpenProcess(PROCESS_SYNCHRONIZE | PROCESS_TERMINATE, 0, pid) }).ok();
        let mut theirs: HANDLE = std::ptr::null_mut();
        if let Some(g) = &game {
            // SAFETY: our handle of the game into the renderer's process (we made it: PROCESS_DUP_HANDLE).
            unsafe {
                DuplicateHandle(
                    GetCurrentProcess(),
                    g.as_raw_handle() as HANDLE,
                    self.process.as_raw_handle() as HANDLE,
                    &mut theirs,
                    PROCESS_SYNCHRONIZE,
                    0,
                    0,
                )
            };
            self.watch.game.store(g.as_raw_handle() as usize, Ordering::SeqCst);
        }
        let msg = format!("game\npid={pid}\nhandle={:#x}\n", theirs as usize);
        let _ = send(self.to_renderer.as_raw_handle() as HANDLE, &msg);
        self.game = game;
        let ended = self.watch.ended.lock().unwrap_or_else(std::sync::PoisonError::into_inner).is_some();
        if ended {
            tracing::warn!("render: the renderer process ended as the game started: the game ends");
            let w = self.watch.clone();
            let g = self.watch.game.load(Ordering::SeqCst);
            std::thread::spawn(move || end_game(&w, g));
        }
    }

    /// The game ended: the renderer told and waited for at most [`super::RENDERER_GRACE`], then terminated. Its end.
    pub fn game_ended(mut self) -> Option<RendererEnd> {
        self.watch.game_done.store(true, Ordering::SeqCst);
        self.watch.game.store(usize::MAX, Ordering::SeqCst);
        self.control.mark_gone(layout::SIDE_GAME);
        let _ = send(self.to_renderer.as_raw_handle() as HANDLE, "gone\n");
        if !self.wait_end(super::RENDERER_GRACE) {
            tracing::warn!("render: the renderer process did not end with the game: terminated");
            // SAFETY: our child's handle, open.
            unsafe { TerminateProcess(self.process.as_raw_handle() as HANDLE, 1) };
            self.wait_end(Duration::from_secs(5));
        }
        if let Some(w) = self.waiter.take() {
            let _ = w.join();
        }
        while let Ok(Some(m)) = recv(self.from_renderer.as_raw_handle() as HANDLE, None) {
            if kind(&m) == "fatal" {
                *self.fatal.lock().unwrap_or_else(std::sync::PoisonError::into_inner) =
                    Some(value(&m, "why").unwrap_or("").to_owned());
            }
        }
        let (status, first) =
            self.watch.ended.lock().unwrap_or_else(std::sync::PoisonError::into_inner).take().unwrap_or((None, false));
        let fatal = self.fatal.lock().unwrap_or_else(std::sync::PoisonError::into_inner).take();
        if let Some(f) = &fatal {
            tracing::warn!("render: the renderer process's death notice: {f}");
        }
        Some(RendererEnd {
            pid: self.pid,
            status,
            fatal,
            first,
            crash: self.block.as_ref().map(|b| b.end()),
            started: self.started,
        })
    }

    fn wait_end(&self, t: Duration) -> bool {
        let g = self.watch.ended.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        let (g, _) =
            self.watch.cv.wait_timeout_while(g, t, |e| e.is_none()).unwrap_or_else(std::sync::PoisonError::into_inner);
        g.is_some()
    }

    fn kill_now(&mut self) {
        self.watch.game_done.store(true, Ordering::SeqCst);
        let _ = send(self.to_renderer.as_raw_handle() as HANDLE, "quit\n");
        if !self.wait_end(Duration::from_millis(500)) {
            // SAFETY: our child's handle, open.
            unsafe { TerminateProcess(self.process.as_raw_handle() as HANDLE, 1) };
        }
        if let Some(w) = self.waiter.take() {
            let _ = w.join();
        }
    }

    /// The renderer's process id while it runs (0: none).
    #[must_use]
    pub fn running() -> u32 {
        RENDERER.load(Ordering::SeqCst)
    }

    /// (Linux's signals) Nothing to pass on: a Windows console's Ctrl+C reaches the whole console's processes, and
    /// the renderer's job ends it with the builder.
    pub fn forward(_sig: i32) {}

    /// The split's handles named in a game command's environment (for the confined start's handle list).
    #[must_use]
    pub fn handles_of(cmd: &std::process::Command) -> Vec<RawHandle> {
        let mut out = Vec::new();
        for (k, v) in cmd.get_envs() {
            let Some(v) = v else { continue };
            let k = k.to_string_lossy();
            if [ENV_GUEST, ENV_ARENA, ENV_CONTROL, ENV_PEER, ENV_WAKE].iter().any(|n| k.eq_ignore_ascii_case(n)) {
                out.extend(v.to_string_lossy().split(',').filter_map(parse_handle));
            }
        }
        out
    }
}

impl Drop for Split {
    fn drop(&mut self) {
        if self.waiter.is_some() {
            self.kill_now();
        }
    }
}

/// A handle's text ("0x...") as a handle.
#[must_use]
pub fn parse_handle(s: &str) -> Option<RawHandle> {
    let v = usize::from_str_radix(s.trim().strip_prefix("0x").or_else(|| s.trim().strip_prefix("0X"))?, 16).ok()?;
    (v != 0).then_some(v as RawHandle)
}

/// The game ended after the renderer's end: [`super::GAME_GRACE`] to end by itself, then terminated.
fn end_game(w: &Watch, game: usize) {
    let end = Instant::now() + super::GAME_GRACE;
    while !w.game_done.load(Ordering::SeqCst) && Instant::now() < end {
        std::thread::sleep(Duration::from_millis(20));
    }
    if w.game_done.load(Ordering::SeqCst) {
        return;
    }
    // SAFETY: the game's handle (the Split's, open until game_ended, which sets game_done first).
    unsafe { TerminateProcess(game as HANDLE, 1) };
}

// ---- the role ----

/// rp_role.h `rp_role_handles` (as the Linux role's, with the wake events).
#[repr(C)]
struct Handles {
    size: u32,
    version: u32,
    channel: isize,
    guest_fd: isize,
    arena_fd: isize,
    control_fd: isize,
    guest: *mut std::ffi::c_void,
    guest_size: u64,
    arena: *const std::ffi::c_void,
    arena_size: u64,
    control: *mut std::ffi::c_void,
    control_size: u64,
    wake: [*mut std::ffi::c_void; WAKE_COUNT],
}

fn env_handle(name: &str) -> Option<RawHandle> {
    parse_handle(&std::env::var(name).ok()?)
}

fn map_at(h: RawHandle, at: u64, size: u64, write: bool) -> Result<*mut std::ffi::c_void, String> {
    let access = if write { FILE_MAP_WRITE } else { FILE_MAP_READ };
    // SAFETY: a new view of an inherited section, at an address nothing else holds yet (the role's first act).
    let v = unsafe { MapViewOfFileEx(h as HANDLE, access, 0, 0, size as usize, at as *const std::ffi::c_void) };
    if v.Value.is_null() {
        return Err(std::io::Error::last_os_error().to_string());
    }
    if at != 0 && v.Value as u64 != at {
        // SAFETY: the view just made elsewhere.
        unsafe { UnmapViewOfFile(v) };
        return Err(format!("placed at {:p}, not {at:#x}", v.Value));
    }
    Ok(v.Value)
}

/// The role (`<builder> renderer-role`) on Windows: the sections mapped at their addresses, `longshot_render.dll`
/// loaded and run. Its exit code.
#[must_use]
pub fn role_main() -> i32 {
    let chan = std::env::var(ENV_CHANNEL).ok().and_then(|v| {
        let mut it = v.split(',');
        Some((parse_handle(it.next()?)?, parse_handle(it.next()?)?))
    });
    let refuse = |why: String| -> i32 {
        eprintln!("render: the renderer role refuses: {why}");
        if let Some((_, w)) = chan {
            send(w as HANDLE, &format!("refuse\nwhy={}\n", one_line(&why)));
        }
        3
    };
    let (Some((rd, wr)), Some(guest_h), Some(arena_h), Some(control_h)) =
        (chan, env_handle(ENV_GUEST), env_handle(ENV_ARENA), env_handle(ENV_CONTROL))
    else {
        return refuse("its handles are missing (started by hand?)".into());
    };
    let wake: Vec<RawHandle> =
        std::env::var(ENV_WAKE).unwrap_or_default().split(',').filter_map(parse_handle).collect();
    if wake.len() != WAKE_COUNT {
        return refuse(format!("{} wake-up events, not {WAKE_COUNT}", wake.len()));
    }
    let Some(lib) = std::env::var_os(ENV_LIB) else { return refuse("no library named".into()) };
    for n in [ENV_CHANNEL, ENV_GUEST, ENV_ARENA, ENV_CONTROL, ENV_LIB, ENV_WAKE] {
        // SAFETY: the role's one thread, before anything else runs.
        unsafe { std::env::remove_var(n) };
    }
    let guest = match map_at(guest_h, super::GUEST_BASE, super::GUEST_SIZE, true) {
        Ok(p) => p,
        Err(e) => return refuse(format!("the guest window could not be mapped ({e})")),
    };
    let arena = match map_at(arena_h, super::ARENA_BASE, super::ARENA_SIZE, false) {
        Ok(p) => p,
        Err(e) => return refuse(format!("the render arena could not be mapped ({e})")),
    };
    let control = match map_at(control_h, 0, layout::SIZE, true) {
        Ok(p) => p,
        Err(e) => return refuse(format!("the control arena could not be mapped ({e})")),
    };
    let path = wide(&lib);
    // SAFETY: a NUL-ended path; the library stays loaded for the process.
    let m = unsafe { LoadLibraryW(path.as_ptr()) };
    if m.is_null() {
        return refuse(format!("{} could not be loaded ({})", lib.to_string_lossy(), std::io::Error::last_os_error()));
    }
    // SAFETY: a symbol of the library just loaded.
    let Some(sym) = (unsafe { GetProcAddress(m, c"longshot_render_main".as_ptr().cast()) }) else {
        return refuse("the library has no longshot_render_main".into());
    };
    let mut handles = Handles {
        size: std::mem::size_of::<Handles>() as u32,
        version: super::ROLE_VERSION,
        // (rp_role.h: read in the low 32 bits, write in the high)
        channel: ((rd as usize as u64 & 0xffff_ffff) | ((wr as usize as u64) << 32)) as isize,
        guest_fd: guest_h as isize,
        arena_fd: arena_h as isize,
        control_fd: control_h as isize,
        guest,
        guest_size: super::GUEST_SIZE,
        arena,
        arena_size: super::ARENA_SIZE,
        control,
        control_size: layout::SIZE,
        wake: [std::ptr::null_mut(); WAKE_COUNT],
    };
    for (d, s) in handles.wake.iter_mut().zip(&wake) {
        *d = *s as *mut _;
    }
    // SAFETY: rp_role.h's longshot_render_main_fn; the handles live across the call.
    let main: extern "C" fn(*const Handles) -> i32 = unsafe { std::mem::transmute(sym) };
    main(&raw const handles)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn handles_text() {
        assert_eq!(parse_handle("0x1f4"), Some(0x1f4 as RawHandle));
        assert_eq!(parse_handle("0x0"), None);
        assert_eq!(parse_handle("500"), None);
        assert_eq!(frame("gone\n"), vec![5, 0, 0, 0, b'g', b'o', b'n', b'e', b'\n']);
    }

    #[test]
    fn a_section_is_shared_and_read_only_when_duplicated_so() {
        let s = section(1 << 30, true).unwrap();
        let ro = duplicate(&s, FILE_MAP_READ).unwrap();
        // SAFETY: views of the sections above, unmapped below.
        unsafe {
            let w = MapViewOfFile(s.as_raw_handle() as HANDLE, FILE_MAP_WRITE, 0, 0, 1 << 30);
            assert!(!w.Value.is_null());
            let p = windows_sys::Win32::System::Memory::VirtualAlloc(
                w.Value,
                65536,
                windows_sys::Win32::System::Memory::MEM_COMMIT,
                PAGE_READWRITE,
            );
            assert!(!p.is_null(), "a page of a SEC_RESERVE view commits");
            *(w.Value as *mut u8) = 7;
            let r = MapViewOfFile(ro.as_raw_handle() as HANDLE, FILE_MAP_READ, 0, 0, 1 << 30);
            assert!(!r.Value.is_null());
            assert_eq!(*(r.Value as *const u8), 7, "the commit is the section's");
            assert!(MapViewOfFile(ro.as_raw_handle() as HANDLE, FILE_MAP_WRITE, 0, 0, 65536).Value.is_null());
            UnmapViewOfFile(r);
            UnmapViewOfFile(w);
        }
    }

    #[test]
    fn the_low_folders() {
        let spec = Spec {
            lib: "x".into(),
            game_dir: r"C:\g".into(),
            cache_dir: Some(r"C:\c".into()),
            log_dir: r"C:\g\logs".into(),
            env: vec![],
            confine: true,
            settings: None,
        };
        let v = low_folders(&spec, Some(std::path::Path::new(r"C:\nowhere")));
        assert_eq!(v[0], std::path::PathBuf::from(r"C:\c"));
        assert!(v.contains(&std::path::PathBuf::from(r"C:\g\cache")));
        assert!(v.contains(&std::path::Path::new(r"C:\nowhere").join("Longshot").join("shaders")));
    }
}
