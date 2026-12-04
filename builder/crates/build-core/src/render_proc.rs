//! The renderer in a process of its own (`LONGSHOT_RENDER_PROCESS`): the builder's half. The contract is
//! `gpu/proc/rp_role.h`; the design the renderer-process plan's sections 3, 8.1, 8.2 and 8.5.
//!
//! - [`Split::start`]: the shared memory made (the guest window's memfd, the render arena's, the control arena's with
//!   its header), a control channel, a crash block, then `<builder> renderer-role` started on a thread of its own
//!   that waits for it (`PR_SET_PDEATHSIG` is per thread), confined by the renderer's Landlock profile
//!   ([`crate::sandbox_linux::Profile::Renderer`]). The role says `hello`, takes `start`, runs its import self-test
//!   and answers `ready` or `refuse`. A refusal, a timeout, a role that ends or a layout that differs: `Err(why)`, the
//!   role ended, and the caller starts the game in-process.
//! - [`Split::pass`]: the game's command given the split's handles.
//! - [`Split::game_started`], [`Split::game_ended`]: the two-child supervision. The game's end ends the renderer
//!   (`gone`, then killed after [`RENDERER_GRACE`]); the renderer's end (its `fatal` notice, a crash, an exit) marks
//!   it gone in the control arena and ends the game after [`GAME_GRACE`] (SIGTERM, then SIGKILL).
//! - [`role_main`]: the role itself, dispatched at the very top of the builder's `main` ([`ROLE_ARG`]): the memory
//!   mapped at its addresses before anything else loads, then `longshot_render` loaded and run.
//!
//! The renderer's standard error is the builder's, which [`crate::game_log::StderrTee`] copies into the game's log:
//! its lines start with `render:`.
//!
//! Windows: phase 6's groundwork (render_proc_windows.rs): sections, events, pipes, the renderer at low integrity with a
//! restricted token in a job, the window in the renderer's process. Unverified on real Windows.

use std::path::{Path, PathBuf};

/// The switch (gpu/vk/switches.def): `1` asks for the split.
pub const SWITCH: &str = "LONGSHOT_RENDER_PROCESS";
/// The builder's first argument that starts the role (rp_role.h `RP_ROLE_ARG`).
pub const ROLE_ARG: &str = "renderer-role";
/// The renderer's end of the control channel.
pub const ENV_CHANNEL: &str = "LONGSHOT_RP_CHANNEL";
/// The guest window's memfd (both children).
pub const ENV_GUEST: &str = "LONGSHOT_RP_GUEST";
/// The render arena's memfd (the game's read-write, the renderer's read-only).
pub const ENV_ARENA: &str = "LONGSHOT_RP_ARENA";
/// The control arena's memfd (both).
pub const ENV_CONTROL: &str = "LONGSHOT_RP_CONTROL";
/// The path of `longshot_render.so`.
pub const ENV_LIB: &str = "LONGSHOT_RP_LIB";
/// rp_role.h `RP_ROLE_VERSION`.
pub const ROLE_VERSION: u32 = 1;
/// How long the role has to answer `ready` (rp_role.h `RP_READY_TIMEOUT_MS`).
pub const READY_TIMEOUT: std::time::Duration = std::time::Duration::from_millis(10_000);
/// After the game ends, how long the renderer has to end before it is killed.
pub const RENDERER_GRACE: std::time::Duration = std::time::Duration::from_secs(2);
/// After the renderer ends, how long the game has to end (as on a close) before it is ended.
pub const GAME_GRACE: std::time::Duration = std::time::Duration::from_secs(5);
/// The renderer's library, beside the game's program.
pub const LIB_NAME: &str = if cfg!(windows) { "longshot_render.dll" } else { "longshot_render.so" };

/// `rt/a64.h` A64_HOST_BASE: the guest window's address in both children.
pub const GUEST_BASE: u64 = 0x1000_0000_0000;
/// host/hos.h HOS_GUEST_SPACE: 512 GB.
pub const GUEST_SIZE: u64 = 1 << 39;
/// gpu/render/render_arena.h RENDER_ARENA_BASE.
pub const ARENA_BASE: u64 = 0x1081_0000_0000;
/// gpu/render/render_arena.h RENDER_ARENA_SIZE.
pub const ARENA_SIZE: u64 = 64 << 30;

/// The control arena's layout (gpu/proc/rp_shared.h), the numbers its layout hash is made from.
pub mod layout {
    /// "RXP1"
    pub const MAGIC: u32 = 0x3150_5852;
    /// RP_VERSION
    pub const VERSION: u32 = 1;
    /// RP_PAGE
    pub const PAGE: u64 = 4096;
    /// RP_SLOTS
    pub const SLOTS: u64 = 128;
    /// RP_ARGS
    pub const ARGS: u64 = 8;
    /// RP_SLOT_PAYLOAD
    pub const SLOT_PAYLOAD: u64 = 64 * 1024;
    /// sizeof(rp_slot)
    pub const SLOT_SIZE: u64 = 128;
    /// RP_STATE_OFF
    pub const STATE_OFF: u64 = PAGE;
    /// sizeof(rp_state): the shared state (the counters, the marks' ring, the key presses)
    pub const STATE_SIZE: u64 = 63016;
    /// RP_STATE_PAGES
    pub const STATE_PAGES: u64 = 16;
    /// RP_MARKS
    pub const MARKS: u64 = 15360;
    /// RP_INPUT_PAGES: the window's input, the renderer's for the game (gpu/proc/rp_input.h)
    pub const INPUT_PAGES: u64 = 16;
    /// RP_INPUT_OFF
    pub const INPUT_OFF: u64 = STATE_OFF + STATE_PAGES * PAGE;
    /// RP_SLOTS_OFF
    pub const SLOTS_OFF: u64 = INPUT_OFF + INPUT_PAGES * PAGE;
    /// RP_PAYLOAD_OFF
    pub const PAYLOAD_OFF: u64 = SLOTS_OFF + SLOTS * SLOT_SIZE;
    /// RP_QMARK_BYTES: one of invalidate_quick's marks' copies, a bit a page below 512 GB
    pub const QMARK_BYTES: u64 = 1 << 24;
    /// RP_QMARKS_OFF
    pub const QMARKS_OFF: u64 = PAYLOAD_OFF + SLOTS * SLOT_PAYLOAD;
    /// RP_PUB_OFF: what the renderer publishes for the game (capabilities, renderer_status)
    pub const PUB_OFF: u64 = QMARKS_OFF + 3 * QMARK_BYTES;
    /// RP_PUB_BYTES
    pub const PUB_BYTES: u64 = 1 << 16;
    /// RP_PUB_STATUS
    pub const PUB_STATUS: u64 = 40960;
    /// RP_PUB_VIEW
    pub const PUB_VIEW: u64 = 45056;
    /// RP_PUB_JITTER
    pub const PUB_JITTER: u64 = 49152;
    /// RP_INV_OFF: the slow invalidate's state and the game's notes (gpu/proc/rp_inval.h)
    pub const INV_OFF: u64 = PUB_OFF + PUB_BYTES;
    /// RP_INV_BYTES
    pub const INV_BYTES: u64 = 2 << 20;
    /// RP_RANGES_OFF: the GPU-mapped guest ranges the game publishes
    pub const RANGES_OFF: u64 = INV_OFF + INV_BYTES;
    /// RP_RANGES_BYTES
    pub const RANGES_BYTES: u64 = 128 << 10;
    /// RP_DIRTY_OFF: the game's write marks (builder/rt's a64_dirty), mapped by the game over its module's table
    pub const DIRTY_OFF: u64 = RANGES_OFF + RANGES_BYTES;
    /// RP_DIRTY_BYTES: A64_DIRTY_PAGES, a byte a page
    pub const DIRTY_BYTES: u64 = 128 << 20;
    /// RP_DIRTY_REGION: a page more, the module's table need not start on one
    pub const DIRTY_REGION: u64 = DIRTY_BYTES + 4096;
    /// RP_ARENA_SIZE
    pub const SIZE: u64 = DIRTY_OFF + DIRTY_REGION;
    /// sizeof(rp_header)
    pub const HEADER_SIZE: u64 = 72;
    /// offsetof(rp_header, gone)
    pub const GONE_OFF: usize = 32;
    /// The sides (RP_SIDE_GAME, RP_SIDE_RENDER).
    pub const SIDE_GAME: usize = 0;
    /// See [`SIDE_GAME`].
    pub const SIDE_RENDER: usize = 1;

    /// rp_shared.h `rp_layout_hash`: FNV-1a over the layout's numbers, each as 8 little-endian bytes.
    #[must_use]
    pub fn hash() -> u64 {
        let v: [u64; 91] = [
            u64::from(MAGIC),
            u64::from(VERSION),
            PAGE,
            SLOTS,
            ARGS,
            SLOT_PAYLOAD,
            STATE_OFF,
            SLOTS_OFF,
            PAYLOAD_OFF,
            SIZE,
            3, // RP_DIR_SHIFT
            4, // RP_SEQ_SHIFT
            SLOT_SIZE,
            0,  // state
            4,  // owner
            8,  // op
            12, // status
            16, // off
            20, // len
            24, // arg
            HEADER_SIZE,
            8,  // layout_hash
            16, // size
            24, // slots
            32, // gone
            40, // door
            48, // attached
            56, // calls_hash
            STATE_SIZE,
            0,  // fence
            8,  // replayed
            16, // maps_gen
            24, // serving
            STATE_PAGES,
            MARKS,
            32,    // mark_head
            40,    // mark_tail
            48,    // key_press
            304,   // marks
            61744, // quick_local
            QMARK_BYTES,
            QMARKS_OFF,
            INPUT_OFF,
            INPUT_PAGES,
            61752, // pub_seq
            61760, // pub_want
            61768, // caps_ret
            61776, // status_ret
            61784, // present_seq
            61792, // mt_want
            61800, // slept
            61816, // mt
            61848, // mt_ret
            61856, // list_gen
            PUB_OFF,
            PUB_BYTES,
            PUB_STATUS,
            INV_OFF,
            INV_BYTES,
            1_151_072, // sizeof(rp_inval)
            4096,      // RP_INV_NOTES
            65536,     // RP_INV_WB
            64,        // notes
            98_368,    // wb
            24,        // sizeof(rp_inv_note)
            16,        // sizeof(rp_inv_wb)
            61880, // mods_prompt
            61888, // mods_changed
            61896, // text_seq
            61904, // view_ret
            PUB_VIEW,
            PUB_JITTER,
            61912, // collect_seq
            61920, // cap_seq
            61928, // cap_gen
            61936, // cap_n
            61944, // cap_ranges
            64,    // RP_CAP_RANGES
            62968, // pad_raw
            62976, // aspect_bits
            62984, // dirty_shared
            4096,  // RP_RANGES_MAX
            RANGES_OFF,
            RANGES_BYTES,
            DIRTY_OFF,
            DIRTY_BYTES,
            64, // rp_ranges.r
            62992, // dirty_delta
            63000, // dirty_lo
            63008, // dirty_hi
            DIRTY_REGION,
        ];
        let mut h: u64 = 0xcbf2_9ce4_8422_2325;
        for x in v {
            for b in 0..8 {
                h = (h ^ ((x >> (8 * b)) & 0xff)).wrapping_mul(0x0000_0100_0000_01b3);
            }
        }
        h
    }

    /// The header written over zeroed memory (rp_transport.c `rp_arena_init`): magic last.
    pub fn init(arena: &mut [u8]) {
        let put32 = |a: &mut [u8], at: usize, v: u32| a[at..at + 4].copy_from_slice(&v.to_le_bytes());
        let put64 = |a: &mut [u8], at: usize, v: u64| a[at..at + 8].copy_from_slice(&v.to_le_bytes());
        put32(arena, 4, VERSION);
        put64(arena, 8, hash());
        put64(arena, 16, SIZE);
        put32(arena, 24, SLOTS as u32);
        put32(arena, 28, SLOT_PAYLOAD as u32);
        std::sync::atomic::fence(std::sync::atomic::Ordering::SeqCst);
        put32(arena, 0, MAGIC);
    }
}

/// Whether the split is tried: on by default (Linux and Windows), off only when the switch says `0`, `off`, `false` or
/// `no`. Tried, any refusal before the game starts (no library, the import self-test, a death or silence before ready)
/// starts the game with the renderer in-process, the reason logged ([`take_fallback`]).
#[must_use]
pub fn asked(v: Option<&std::ffi::OsStr>) -> bool {
    !v.and_then(|v| v.to_str())
        .is_some_and(|v| matches!(v.trim().to_ascii_lowercase().as_str(), "0" | "off" | "false" | "no"))
}

/// The renderer's end, after the run: for the log and its crash record.
#[derive(Debug)]
pub struct RendererEnd {
    /// The renderer's process.
    pub pid: u32,
    /// How it ended (None: it could not be waited for).
    pub status: Option<std::process::ExitStatus>,
    /// Its death notice (`fatal`), when it sent one.
    pub fatal: Option<String>,
    /// Whether it ended before the game did (the game was then ended by the builder).
    pub first: bool,
    /// Its crash block's end (Linux; `None` without a block).
    pub crash: Option<crate::crash_block::End>,
    /// When it started (crash::store::now's clock: seconds since the epoch).
    pub started: i64,
}

static LAST_END: std::sync::Mutex<Option<RendererEnd>> = std::sync::Mutex::new(None);

/// The last run's renderer's end ([`crate::run_game_with`] with the split on), taken.
pub fn take_end() -> Option<RendererEnd> {
    LAST_END.lock().unwrap_or_else(std::sync::PoisonError::into_inner).take()
}

/// The last run's fallback reason: why the split was asked for and the game ran in-process.
static LAST_FALLBACK: std::sync::Mutex<Option<String>> = std::sync::Mutex::new(None);

/// Why the last start asked for the split and ran the game in-process, taken.
pub fn take_fallback() -> Option<String> {
    LAST_FALLBACK.lock().unwrap_or_else(std::sync::PoisonError::into_inner).take()
}

#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
pub(crate) fn set_fallback(why: String) {
    *LAST_FALLBACK.lock().unwrap_or_else(std::sync::PoisonError::into_inner) = Some(why);
}

#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
pub(crate) fn set_end(end: RendererEnd) {
    *LAST_END.lock().unwrap_or_else(std::sync::PoisonError::into_inner) = Some(end);
}

static ROLE_EXE: std::sync::OnceLock<PathBuf> = std::sync::OnceLock::new();

/// The program started as the role: the builder's own executable, or (tests) a stand-in that dispatches
/// [`ROLE_ARG`] to [`role_main`] as the builder's `main` does. Set once.
pub fn set_role_exe(p: PathBuf) {
    let _ = ROLE_EXE.set(p);
}

static NO_WINDOW_OK: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// (tests) A role whose library has no window module (rp_main.c built with `RP_NO_WINDOW`) is accepted on Windows. Never
/// from an environment variable: a program calls it, so no player's or launcher's environment can start a game split
/// with no window.
pub fn accept_no_window() {
    NO_WINDOW_OK.store(true, std::sync::atomic::Ordering::SeqCst);
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn no_window_ok() -> bool {
    NO_WINDOW_OK.load(std::sync::atomic::Ordering::SeqCst)
}

/// The game's RomFS files the renderer reads at its start (the menu's fonts), as the builder reads them from its own index
/// of the .nup in the game's folder: (path in the RomFS, bytes). Set by the builder's `main` (build-core cannot read the
/// index: game-files depends on it); none set, or none found, and the renderer draws with its own font.
pub type FontSource = fn(&Path) -> Vec<(String, Vec<u8>)>;
static FONT_SOURCE: std::sync::OnceLock<FontSource> = std::sync::OnceLock::new();

/// The renderer's fonts' source ([`FontSource`]). Set once.
pub fn set_font_source(f: FontSource) {
    let _ = FONT_SOURCE.set(f);
}

/// The paths under the game's RomFS a [`FontSource`] gives: what gpu/vk/vk_game_font.h reads.
#[must_use]
pub fn is_font_file(rel: &str) -> bool {
    rel == "Pack/ZsDic.pack.zs"
        || (rel.starts_with("Font2/Scalable/")
            && (rel.ends_with(".bfotf.zs") || rel.ends_with(".bfttf.zs"))
            && !rel.contains(".."))
}

/// gpu/proc/rp_font_pack.h's [`RP_FONT_PACK_MAX`]: the most a pack holds.
pub const FONT_PACK_MAX: usize = 64 << 20;

/// The renderer's fonts packed as gpu/proc/rp_font_pack.h reads them: "LSFONTS1", the count, then each file's name and
/// data lengths, name and data, padded to 8 bytes. Files past 256, a name past 512 bytes or a pack past
/// [`FONT_PACK_MAX`] are left out.
#[must_use]
pub fn font_pack(files: &[(String, Vec<u8>)]) -> Vec<u8> {
    let pad = |v: &mut Vec<u8>| v.resize(v.len().next_multiple_of(8), 0);
    let mut body = Vec::new();
    let mut count = 0u64;
    for (name, data) in files.iter().take(256) {
        if name.len() > 512 || body.len() + 32 + name.len() + data.len() + 16 > FONT_PACK_MAX - 16 {
            continue;
        }
        body.extend_from_slice(&(name.len() as u64).to_le_bytes());
        body.extend_from_slice(&(data.len() as u64).to_le_bytes());
        body.extend_from_slice(name.as_bytes());
        pad(&mut body);
        body.extend_from_slice(data);
        pad(&mut body);
        count += 1;
    }
    let mut out = Vec::with_capacity(16 + body.len());
    out.extend_from_slice(b"LSFONTS1");
    out.extend_from_slice(&count.to_le_bytes());
    out.extend_from_slice(&body);
    out
}

static LIB_OVERRIDE: std::sync::OnceLock<PathBuf> = std::sync::OnceLock::new();

/// (tests) The library every split loads, over [`Spec::of`]'s choice. Set once.
pub fn set_lib(p: PathBuf) {
    let _ = LIB_OVERRIDE.set(p);
}

#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
fn role_exe() -> std::io::Result<PathBuf> {
    match ROLE_EXE.get() {
        Some(p) => Ok(p.clone()),
        None => std::env::current_exe(),
    }
}

/// What the role is started with, from the game's command.
#[derive(Debug, Clone)]
pub struct Spec {
    /// `longshot_render.so`.
    pub lib: PathBuf,
    /// The game's folder (its program's).
    pub game_dir: PathBuf,
    /// The shader cache (`LONGSHOT_SHADER_CACHE`), when there is one.
    pub cache_dir: Option<PathBuf>,
    /// The game's logs folder.
    pub log_dir: PathBuf,
    /// The environment given the role: the game's own variables but the handles only the game has.
    pub env: Vec<(std::ffi::OsString, std::ffi::OsString)>,
    /// Confined (`HOS_SANDBOX` not off).
    pub confine: bool,
    /// The game's settings file (crate::settings_folder), read for the Headset row alone: with it on, the headset's
    /// OpenXR runtime is the renderer's box's (crate::addons' headset entries; Windows: not at low integrity).
    pub settings: Option<PathBuf>,
}

impl Spec {
    /// The spec for the game `cmd` starts: its folder, its variables. The library: `LONGSHOT_RP_LIB` from the real
    /// environment (a test's), else [`LIB_NAME`] beside the game's program.
    #[must_use]
    pub fn of(cmd: &std::process::Command) -> Spec {
        let program = PathBuf::from(cmd.get_program());
        let program = program.canonicalize().unwrap_or(program);
        let game_dir = program.parent().map_or_else(|| PathBuf::from("."), Path::to_path_buf);
        let lib = LIB_OVERRIDE.get().cloned().or_else(|| std::env::var_os(ENV_LIB).map(PathBuf::from));
        let lib = lib.unwrap_or_else(|| game_dir.join(LIB_NAME));
        let mut env = Vec::new();
        let mut cache_dir = None;
        let mut sandbox = std::env::var_os("HOS_SANDBOX");
        for (k, v) in cmd.get_envs() {
            let Some(v) = v else { continue };
            let name = k.to_string_lossy();
            if name == "HOS_SANDBOX" {
                sandbox = Some(v.to_owned());
            }
            if name == "LONGSHOT_SHADER_CACHE" {
                cache_dir = Some(PathBuf::from(v));
            }
            // (the game's handles stay the game's: its channel, pads, files, crash block, .nup)
            if crate::env_own::own(&name) || name == "LONGSHOT_BUILDER_CHANNEL" {
                continue;
            }
            env.push((k.to_owned(), v.to_owned()));
        }
        let confine = !matches!(sandbox.as_deref().and_then(|s| s.to_str()).map(str::trim), Some("0"));
        let log_dir = crate::game_layout::diagnostics(&game_dir).join("logs");
        Spec { lib, game_dir, cache_dir, log_dir, env, confine, settings: None }
    }
}

/// CPU numbers (ascending) as the start message's `cpus` says them: `0-3,8,10-11`.
#[must_use]
pub fn cpu_ranges(cpus: &[usize]) -> String {
    let mut out = String::new();
    let mut i = 0;
    while i < cpus.len() {
        let mut j = i;
        while j + 1 < cpus.len() && cpus[j + 1] == cpus[j] + 1 {
            j += 1;
        }
        if !out.is_empty() {
            out.push(',');
        }
        out += &if j > i { format!("{}-{}", cpus[i], cpus[j]) } else { cpus[i].to_string() };
        i = j + 1;
    }
    out
}

#[cfg(target_os = "linux")]
pub use linux::{Split, role_main};

#[cfg(windows)]
#[path = "render_proc_windows.rs"]
mod windows;
#[cfg(windows)]
pub use windows::{ENV_PEER, ENV_WAKE, Split, low_folders, parse_handle, role_main};

#[cfg(not(any(target_os = "linux", windows)))]
pub use other::{Split, role_main};

#[cfg(not(any(target_os = "linux", windows)))]
mod other {
    use super::Spec;

    /// Windows and others: the split is not built yet (phase 6): always refused, the game runs in-process.
    pub struct Split;

    impl Split {
        /// Refused: not built here yet.
        ///
        /// # Errors
        ///
        /// Always.
        pub fn start(_spec: &Spec) -> Result<Split, String> {
            Err("the renderer process is built for Linux only so far".into())
        }
        /// Nothing.
        pub fn pass(&self, _cmd: &mut std::process::Command) {}
        /// Nothing.
        pub fn game_started(&mut self, _pid: u32) {}
        /// Nothing.
        pub fn game_ended(self) -> Option<super::RendererEnd> {
            None
        }
        /// Nothing.
        pub fn forward(_sig: i32) {}
        /// None.
        #[must_use]
        pub fn running() -> u32 {
            0
        }
    }

    /// The role: not built here yet.
    #[must_use]
    pub fn role_main() -> i32 {
        eprintln!("render: the renderer process is built for Linux only so far");
        3
    }
}

#[cfg(target_os = "linux")]
#[allow(unsafe_code)]
mod linux {
    use super::{ENV_ARENA, ENV_CHANNEL, ENV_CONTROL, ENV_GUEST, ENV_LIB, RendererEnd, Spec, layout};
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
    use std::os::unix::process::CommandExt;
    use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
    use std::sync::{Arc, Condvar, Mutex};
    use std::time::{Duration, Instant};

    /// The renderer's pid while it runs (SIGTERM and SIGINT passed on to it: crate::sys's handler).
    static RENDERER: AtomicI32 = AtomicI32::new(0);

    fn memfd(name: &std::ffi::CStr, size: u64, seal: bool) -> std::io::Result<OwnedFd> {
        // SAFETY: a name the kernel copies; the returned descriptor is owned at once.
        let fd = unsafe { libc::memfd_create(name.as_ptr(), libc::MFD_CLOEXEC | libc::MFD_ALLOW_SEALING) };
        if fd < 0 {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: just made, owned by nothing else.
        let fd = unsafe { OwnedFd::from_raw_fd(fd) };
        // SAFETY: plain calls on the descriptor owned above.
        if unsafe { libc::ftruncate(fd.as_raw_fd(), size as libc::off_t) } != 0 {
            return Err(std::io::Error::last_os_error());
        }
        if seal {
            // (as host/hos_main.c seals its own: udmabuf wants it unable to shrink)
            unsafe { libc::fcntl(fd.as_raw_fd(), libc::F_ADD_SEALS, libc::F_SEAL_SHRINK | libc::F_SEAL_GROW) };
        }
        Ok(fd)
    }

    /// The fonts' pack in a memfd sealed whole (no write, grow or shrink), opened again read-only: what the start message
    /// passes. None when it cannot be made (the renderer then draws with its own font).
    fn font_memfd(pack: &[u8]) -> Option<OwnedFd> {
        let fd = memfd(c"longshot-render-fonts", pack.len() as u64, false).ok()?;
        // SAFETY: the descriptor owned above, a buffer of pack.len() bytes.
        let wrote = unsafe { libc::pwrite(fd.as_raw_fd(), pack.as_ptr().cast(), pack.len(), 0) };
        if usize::try_from(wrote).ok() != Some(pack.len()) {
            return None;
        }
        // SAFETY: fcntl on the descriptor owned above.
        unsafe {
            libc::fcntl(
                fd.as_raw_fd(),
                libc::F_ADD_SEALS,
                libc::F_SEAL_SHRINK | libc::F_SEAL_GROW | libc::F_SEAL_WRITE | libc::F_SEAL_SEAL,
            )
        };
        read_only(&fd).ok()
    }

    /// `fd` opened again, read-only (a write mapping of it is refused).
    fn read_only(fd: &OwnedFd) -> std::io::Result<OwnedFd> {
        let path = std::ffi::CString::new(format!("/proc/self/fd/{}", fd.as_raw_fd())).unwrap_or_default();
        // SAFETY: a NUL-terminated path; the descriptor returned is owned at once.
        let r = unsafe { libc::open(path.as_ptr(), libc::O_RDONLY | libc::O_CLOEXEC) };
        if r < 0 {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: just opened.
        Ok(unsafe { OwnedFd::from_raw_fd(r) })
    }

    /// The control arena mapped in the builder: its header written, its `gone` words set at a death.
    struct Control {
        ptr: *mut u8,
    }
    // SAFETY: a shared mapping that lives as long as this value; only atomics and the futex wake touch it across threads.
    unsafe impl Send for Control {}
    unsafe impl Sync for Control {}

    impl Control {
        fn map(fd: &OwnedFd) -> std::io::Result<Control> {
            // SAFETY: a new shared mapping of a memfd of this size, unmapped in drop.
            let p = unsafe {
                libc::mmap(
                    std::ptr::null_mut(),
                    layout::SIZE as usize,
                    libc::PROT_READ | libc::PROT_WRITE,
                    libc::MAP_SHARED,
                    fd.as_raw_fd(),
                    0,
                )
            };
            if p == libc::MAP_FAILED {
                return Err(std::io::Error::last_os_error());
            }
            let c = Control { ptr: p.cast() };
            // SAFETY: the header's page, mapped above, read and written by this thread alone before any child exists.
            layout::init(unsafe { std::slice::from_raw_parts_mut(c.ptr, layout::PAGE as usize) });
            Ok(c)
        }

        /// rp_transport.c `rp_arena_mark_gone`: the flag set, every slot's and door's waiter woken (each side
        /// rechecks within 100 ms in any case).
        fn mark_gone(&self, side: usize) {
            // SAFETY: inside the mapping; an aligned u32 the children read atomically.
            let gone = unsafe { &*self.ptr.add(layout::GONE_OFF + 4 * side).cast::<std::sync::atomic::AtomicU32>() };
            gone.store(1, Ordering::SeqCst);
            let wake = |off: usize| {
                // SAFETY: an aligned word of the mapping; FUTEX_WAKE (shared) only reads its address.
                unsafe { libc::syscall(libc::SYS_futex, self.ptr.add(off), libc::FUTEX_WAKE, i32::MAX, 0, 0, 0) };
            };
            for s in 0..layout::SLOTS as usize {
                wake(layout::SLOTS_OFF as usize + s * layout::SLOT_SIZE as usize);
            }
            wake(40);
            wake(44);
        }
    }

    impl Drop for Control {
        fn drop(&mut self) {
            // SAFETY: the mapping made in map, of that size.
            unsafe { libc::munmap(self.ptr.cast(), layout::SIZE as usize) };
        }
    }

    fn send(fd: RawFd, msg: &str, pass: Option<RawFd>) -> bool {
        let mut iov = libc::iovec { iov_base: msg.as_ptr() as *mut libc::c_void, iov_len: msg.len() };
        // SAFETY: a zeroed msghdr is a valid empty one; every pointer set below lives across the call.
        let mut mh: libc::msghdr = unsafe { std::mem::zeroed() };
        mh.msg_iov = &raw mut iov;
        mh.msg_iovlen = 1;
        let mut ctl = [0u8; 64];
        if let Some(p) = pass {
            mh.msg_control = ctl.as_mut_ptr().cast();
            // SAFETY: CMSG_SPACE only computes.
            mh.msg_controllen = unsafe { libc::CMSG_SPACE(4) } as usize;
            // SAFETY: the control buffer is large enough for one descriptor's header and data.
            unsafe {
                let c = libc::CMSG_FIRSTHDR(&raw const mh);
                (*c).cmsg_level = libc::SOL_SOCKET;
                (*c).cmsg_type = libc::SCM_RIGHTS;
                (*c).cmsg_len = libc::CMSG_LEN(4) as usize;
                std::ptr::copy_nonoverlapping((&raw const p).cast::<u8>(), libc::CMSG_DATA(c), 4);
            }
        }
        // SAFETY: as above.
        unsafe { libc::sendmsg(fd, &raw const mh, libc::MSG_NOSIGNAL) == msg.len() as isize }
    }

    /// One message, waited for at most `timeout` (None: not at all). `Ok(None)`: none came; `Err`: the channel ended.
    fn recv(fd: RawFd, timeout: Option<Duration>) -> Result<Option<String>, ()> {
        let ms = timeout.map_or(0, |t| i32::try_from(t.as_millis()).unwrap_or(i32::MAX));
        let mut p = libc::pollfd { fd, events: libc::POLLIN, revents: 0 };
        // SAFETY: one pollfd, live across the call.
        let r = unsafe { libc::poll(&raw mut p, 1, ms) };
        if r <= 0 {
            return Ok(None);
        }
        let mut buf = vec![0u8; 4096];
        // SAFETY: the buffer is ours, of that length.
        let n = unsafe { libc::recv(fd, buf.as_mut_ptr().cast(), buf.len(), libc::MSG_DONTWAIT) };
        if n <= 0 {
            return if n < 0 && std::io::Error::last_os_error().kind() == std::io::ErrorKind::WouldBlock {
                Ok(None)
            } else {
                Err(())
            };
        }
        buf.truncate(n as usize);
        Ok(Some(String::from_utf8_lossy(&buf).into_owned()))
    }

    fn kind(m: &str) -> &str {
        m.lines().next().unwrap_or("")
    }

    fn value<'a>(m: &'a str, key: &str) -> Option<&'a str> {
        m.lines().skip(1).find_map(|l| l.strip_prefix(key).and_then(|r| r.strip_prefix('=')))
    }

    /// One line's value made safe for the channel (no newline).
    fn one_line(s: &str) -> String {
        s.replace(['\n', '\r'], " ")
    }

    /// The waiter's shared state.
    struct Watch {
        /// The game's pid once started (0 before, -1 once it ended).
        game: AtomicI32,
        /// Set by the waiter when the renderer has ended; its end with it.
        ended: Mutex<Option<(Option<std::process::ExitStatus>, bool)>>,
        cv: Condvar,
        /// Set once the game has ended: the renderer's end is then expected.
        game_done: AtomicBool,
        /// Set while the handshake reads the channel: the waiter then leaves its messages to it (both reading one
        /// channel, the waiter took a refusal the handshake waited for, which then read the channel closed).
        talking: AtomicBool,
    }

    /// The renderer process running, ready: the split's handles and its waiter.
    pub struct Split {
        pid: u32,
        channel: OwnedFd,
        guest: OwnedFd,
        arena: OwnedFd,
        control_fd: OwnedFd,
        control: Arc<Control>,
        watch: Arc<Watch>,
        waiter: Option<std::thread::JoinHandle<()>>,
        block: Option<Arc<crate::crash_block::Block>>,
        /// What the self-test found (host or dmabuf).
        pub import: String,
        /// The GPU's name.
        pub device: String,
        started: i64,
        fatal: Arc<Mutex<Option<String>>>,
    }

    impl Split {
        /// The renderer role started and its `ready` waited for (see the module's text).
        ///
        /// # Errors
        ///
        /// Why the split is off for this run (the role refused, did not answer in time, ended, or something could
        /// not be made): the role is ended by then.
        pub fn start(spec: &Spec) -> Result<Split, String> {
            if !spec.lib.is_file() {
                return Err(format!("no {} at {}", super::LIB_NAME, spec.lib.display()));
            }
            let exe = super::role_exe().map_err(|e| format!("the builder's own program is not found ({e})"))?;
            let guest = memfd(c"longshot-guest", super::GUEST_SIZE, true)
                .map_err(|e| format!("the guest window's memfd could not be made ({e})"))?;
            let arena = memfd(c"longshot-render-arena", super::ARENA_SIZE, true)
                .map_err(|e| format!("the render arena's memfd could not be made ({e})"))?;
            let arena_ro = read_only(&arena).map_err(|e| format!("the render arena could not be reopened ({e})"))?;
            let control_fd = memfd(c"longshot-control", layout::SIZE, true)
                .map_err(|e| format!("the control arena's memfd could not be made ({e})"))?;
            let control = Arc::new(Control::map(&control_fd).map_err(|e| format!("the control arena ({e})"))?);
            let mut pair = [0; 2];
            // SAFETY: two ints for the kernel to fill.
            if unsafe {
                libc::socketpair(libc::AF_UNIX, libc::SOCK_SEQPACKET | libc::SOCK_CLOEXEC, 0, pair.as_mut_ptr())
            } != 0
            {
                return Err(format!("no control channel ({})", std::io::Error::last_os_error()));
            }
            // SAFETY: just made, each owned once.
            let (ours, theirs) = unsafe { (OwnedFd::from_raw_fd(pair[0]), OwnedFd::from_raw_fd(pair[1])) };
            let block = crate::crash_block::Block::new()
                .map_err(|e| tracing::info!("render: no crash block for the renderer ({e}): a crash is not recorded"))
                .ok()
                .map(Arc::new);

            let mut cmd = std::process::Command::new(&exe);
            cmd.arg(super::ROLE_ARG)
                .current_dir(&spec.game_dir)
                .stdin(std::process::Stdio::null())
                .envs(spec.env.iter().map(|(k, v)| (k, v)))
                .env(ENV_CHANNEL, theirs.as_raw_fd().to_string())
                .env(ENV_GUEST, guest.as_raw_fd().to_string())
                .env(ENV_ARENA, arena_ro.as_raw_fd().to_string())
                .env(ENV_CONTROL, control_fd.as_raw_fd().to_string())
                .env(ENV_LIB, &spec.lib);
            if let Some(b) = &block {
                b.prepare(&mut cmd);
            }
            let keep = [theirs.as_raw_fd(), guest.as_raw_fd(), arena_ro.as_raw_fd(), control_fd.as_raw_fd()];
            // SAFETY: fcntl only, between fork and exec, on copied integers.
            unsafe {
                cmd.pre_exec(move || {
                    for fd in keep {
                        if libc::fcntl(fd, libc::F_SETFD, 0) != 0 {
                            return Err(std::io::Error::last_os_error());
                        }
                    }
                    Ok(())
                });
            }
            crate::sys::tie(&mut cmd);
            let confinement = if spec.confine {
                crate::sandbox_linux::confine_renderer(&mut cmd, spec, &exe)
            } else {
                tracing::info!("render: HOS_SANDBOX=0: the renderer process is not confined");
                None
            };
            if let Some(c) = &confinement {
                for n in &c.notes {
                    tracing::info!("{n}");
                }
            }

            let watch = Arc::new(Watch {
                game: AtomicI32::new(0),
                ended: Mutex::new(None),
                cv: Condvar::new(),
                game_done: AtomicBool::new(false),
                talking: AtomicBool::new(true),
            });
            let fatal = Arc::new(Mutex::new(None));
            let (tx, rx) = std::sync::mpsc::channel();
            let (w, b, ctl, fat, chan_fd) =
                (watch.clone(), block.clone(), control.clone(), fatal.clone(), ours.as_raw_fd());
            let waiter = std::thread::Builder::new()
                .name("renderer-wait".into())
                .spawn(move || {
                    // (spawned here: PR_SET_PDEATHSIG follows this thread, which lives as long as the renderer)
                    let child = cmd.spawn();
                    drop(cmd);
                    drop(confinement);
                    let child = match child {
                        Ok(c) => c,
                        Err(e) => {
                            let _ = tx.send(Err(e));
                            return;
                        }
                    };
                    let pid = child.id();
                    RENDERER.store(pid as i32, Ordering::SeqCst);
                    let _ = tx.send(Ok(pid));
                    let status = wait(pid, b.as_deref());
                    RENDERER.store(0, Ordering::SeqCst);
                    ctl.mark_gone(layout::SIDE_RENDER);
                    // (its death notice, still in the channel after its end, when nobody else read it; not while the
                    // handshake reads it, which says a death notice itself)
                    if !w.talking.load(Ordering::SeqCst)
                        && fat.lock().unwrap_or_else(std::sync::PoisonError::into_inner).is_none()
                    {
                        while let Ok(Some(m)) = recv(chan_fd, None) {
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
                    if first && game > 0 {
                        // (8.5: the game told, which ends as on a close; ended after a time)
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
            let started = rx.recv();
            // (the renderer's copies: closed once it has them, so its channel's end is its own)
            drop(theirs);
            drop(arena_ro);
            let pid = match started {
                Ok(Ok(pid)) => pid,
                Ok(Err(e)) => {
                    let _ = waiter.join();
                    return Err(format!("the renderer process did not start ({e})"));
                }
                Err(_) => {
                    let _ = waiter.join();
                    return Err("the renderer process did not start".into());
                }
            };
            let mut split = Split {
                pid,
                channel: ours,
                guest,
                arena,
                control_fd,
                control,
                watch,
                waiter: Some(waiter),
                block,
                import: String::new(),
                device: String::new(),
                started: std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .map_or(0, |d| d.as_secs() as i64),
                fatal,
            };
            let shook = split.handshake(spec);
            split.watch.talking.store(false, Ordering::SeqCst);
            match shook {
                Ok(()) => Ok(split),
                Err(why) => {
                    split.kill_now();
                    Err(why)
                }
            }
        }

        /// hello, start, then ready or refuse, all within [`super::READY_TIMEOUT`].
        fn handshake(&mut self, spec: &Spec) -> Result<(), String> {
            let deadline = Instant::now() + super::READY_TIMEOUT;
            let fd = self.channel.as_raw_fd();
            let next = |what: &str| -> Result<String, String> {
                loop {
                    let left = deadline.saturating_duration_since(Instant::now());
                    if left.is_zero() {
                        return Err(format!(
                            "the renderer process did not answer {what} within {} s",
                            super::READY_TIMEOUT.as_secs()
                        ));
                    }
                    match recv(fd, Some(left.min(Duration::from_millis(100)))) {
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
            let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
            // SAFETY: a timespec for the kernel to fill.
            unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &raw mut ts) };
            let clock = ts.tv_sec as u64 * 1_000_000_000 + ts.tv_nsec as u64;
            let lang = std::env::var("LANG").unwrap_or_default();
            let start = format!(
                "start\ngame_dir={}\ncache_dir={}\nlog_dir={}\nversion={}\nclock_base={clock}\ncpus={}\nlanguage={}\n",
                one_line(&spec.game_dir.to_string_lossy()),
                one_line(&spec.cache_dir.as_deref().map(|p| p.to_string_lossy()).unwrap_or_default()),
                one_line(&spec.log_dir.to_string_lossy()),
                env!("CARGO_PKG_VERSION"),
                super::cpu_ranges(&allowed_cpus()),
                one_line(&lang),
            );
            // (the menu's fonts from the builder's own index of the .nup, never from the game: a sealed memfd, read-only)
            let fonts = super::FONT_SOURCE.get().map(|f| f(&spec.game_dir)).unwrap_or_default();
            let fonts_fd = (!fonts.is_empty()).then(|| font_memfd(&super::font_pack(&fonts))).flatten();
            if fonts.is_empty() {
                tracing::info!("render: no game fonts for the renderer process: it draws with its own");
            }
            if !send(fd, &start, fonts_fd.as_ref().map(AsRawFd::as_raw_fd)) {
                return Err("the start message could not be sent".into());
            }
            let ready = next("ready")?;
            match kind(&ready) {
                "ready" => {
                    let import = value(&ready, "import").unwrap_or("").to_owned();
                    if import != "host" && import != "dmabuf" {
                        return Err(format!("the renderer process has no import of the guest memory ({import:?})"));
                    }
                    self.import = import;
                    self.device = value(&ready, "device").unwrap_or("").to_owned();
                    tracing::info!(
                        "render: the renderer process {} is ready on {} (guest memory as {})",
                        self.pid,
                        self.device,
                        if self.import == "host" { "host pointers" } else { "dma-bufs" }
                    );
                    Ok(())
                }
                "refuse" => Err(format!("the renderer process refused: {}", value(&ready, "why").unwrap_or(""))),
                "fatal" => Err(format!("the renderer process ended itself: {}", value(&ready, "why").unwrap_or(""))),
                k => Err(format!("the renderer process said {k:?} for ready")),
            }
        }

        /// The game's command given the split's handles: the guest window's memfd, the render arena's (read-write)
        /// and the control arena's, kept across its exec.
        pub fn pass(&self, cmd: &mut std::process::Command) {
            cmd.env(ENV_GUEST, self.guest.as_raw_fd().to_string())
                .env(ENV_ARENA, self.arena.as_raw_fd().to_string())
                .env(ENV_CONTROL, self.control_fd.as_raw_fd().to_string());
            let keep = [self.guest.as_raw_fd(), self.arena.as_raw_fd(), self.control_fd.as_raw_fd()];
            // SAFETY: fcntl only, between fork and exec, on copied integers.
            unsafe {
                cmd.pre_exec(move || {
                    for fd in keep {
                        if libc::fcntl(fd, libc::F_SETFD, 0) != 0 {
                            return Err(std::io::Error::last_os_error());
                        }
                    }
                    Ok(())
                });
            }
        }

        /// The game started (`pid`): the renderer told, a pidfd of it passed. A renderer already gone ends the game
        /// at once (as a renderer's end during the run).
        pub fn game_started(&mut self, pid: u32) {
            self.watch.game.store(pid as i32, Ordering::SeqCst);
            // SAFETY: pidfd_open on a pid of our own child; the descriptor is owned at once.
            let pidfd = unsafe { libc::syscall(libc::SYS_pidfd_open, pid as libc::pid_t, 0) };
            let pidfd = (pidfd >= 0).then(|| unsafe { OwnedFd::from_raw_fd(pidfd as RawFd) });
            let msg = format!("game\npid={pid}\n");
            let _ = send(self.channel.as_raw_fd(), &msg, pidfd.as_ref().map(AsRawFd::as_raw_fd));
            let ended = self.watch.ended.lock().unwrap_or_else(std::sync::PoisonError::into_inner).is_some();
            if ended {
                tracing::warn!("render: the renderer process ended as the game started: the game ends");
                let w = self.watch.clone();
                std::thread::spawn(move || end_game(&w, pid as i32));
            }
        }

        /// The game ended: the renderer told (`gone`, the arena's mark) and waited for at most
        /// [`super::RENDERER_GRACE`], then killed. Its end.
        pub fn game_ended(mut self) -> Option<RendererEnd> {
            self.watch.game_done.store(true, Ordering::SeqCst);
            self.watch.game.store(-1, Ordering::SeqCst);
            self.control.mark_gone(layout::SIDE_GAME);
            let _ = send(self.channel.as_raw_fd(), "gone\n", None);
            if !self.wait_end(super::RENDERER_GRACE) {
                tracing::warn!("render: the renderer process did not end with the game: killed");
                // SAFETY: our child, not reaped (its waiter reaps it).
                unsafe { libc::kill(self.pid as libc::pid_t, libc::SIGKILL) };
                self.wait_end(Duration::from_secs(5));
            }
            if let Some(w) = self.waiter.take() {
                let _ = w.join();
            }
            // (read here: the waiter keeps it while the game runs)
            while let Ok(Some(m)) = recv(self.channel.as_raw_fd(), None) {
                if kind(&m) == "fatal" {
                    *self.fatal.lock().unwrap_or_else(std::sync::PoisonError::into_inner) =
                        Some(value(&m, "why").unwrap_or("").to_owned());
                }
            }
            let (status, first) = self
                .watch
                .ended
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .take()
                .unwrap_or((None, false));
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
            let (g, _) = self
                .watch
                .cv
                .wait_timeout_while(g, t, |e| e.is_none())
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            g.is_some()
        }

        /// Ended at once (a refusal, a timeout): killed and reaped.
        fn kill_now(&mut self) {
            self.watch.game_done.store(true, Ordering::SeqCst);
            let _ = send(self.channel.as_raw_fd(), "quit\n", None);
            if !self.wait_end(Duration::from_millis(500)) {
                // SAFETY: our child, not reaped yet (its waiter reaps it).
                unsafe { libc::kill(self.pid as libc::pid_t, libc::SIGKILL) };
            }
            if let Some(w) = self.waiter.take() {
                let _ = w.join();
            }
        }

        /// The renderer's process id while it runs (0: none).
        #[must_use]
        pub fn running() -> u32 {
            u32::try_from(RENDERER.load(Ordering::SeqCst)).unwrap_or(0)
        }

        /// SIGTERM or SIGINT passed on to the renderer (from crate::sys's handler: async-signal-safe).
        pub fn forward(sig: i32) {
            let r = RENDERER.load(Ordering::SeqCst);
            if r > 0 {
                // SAFETY: kill is async-signal-safe.
                unsafe { libc::kill(r, sig) };
            }
        }
    }

    impl Drop for Split {
        fn drop(&mut self) {
            if self.waiter.is_some() {
                self.kill_now();
            }
        }
    }

    /// The game ended after the renderer's end: [`super::GAME_GRACE`] to end by itself, then SIGTERM, then SIGKILL.
    fn end_game(w: &Watch, game: i32) {
        let gone = || w.game_done.load(Ordering::SeqCst);
        let until = |t: Duration| {
            let end = Instant::now() + t;
            while !gone() && Instant::now() < end {
                std::thread::sleep(Duration::from_millis(20));
            }
            gone()
        };
        if until(super::GAME_GRACE) {
            return;
        }
        // SAFETY: the game's pid, not reaped while game_done is unset (its waiter sets it after).
        unsafe { libc::kill(game, libc::SIGTERM) };
        if until(Duration::from_secs(2)) {
            return;
        }
        unsafe { libc::kill(game, libc::SIGKILL) };
    }

    /// The renderer waited for, its crash stops read through its block (as the game's: crate::sys's wait_game).
    fn wait(pid: u32, block: Option<&crate::crash_block::Block>) -> Option<std::process::ExitStatus> {
        use std::os::unix::process::ExitStatusExt;
        loop {
            let mut status = 0;
            // SAFETY: our own child, reaped only here.
            let got = unsafe { libc::waitpid(pid as libc::pid_t, &raw mut status, libc::WUNTRACED) };
            if got < 0 {
                if std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                return None;
            }
            if libc::WIFSTOPPED(status) {
                if block.is_some_and(|b| b.stopped(pid)) {
                    // SAFETY: our child, stopped.
                    unsafe { libc::kill(pid as libc::pid_t, libc::SIGCONT) };
                }
                continue;
            }
            return Some(std::process::ExitStatus::from_raw(status));
        }
    }

    /// The CPUs the builder may run on, which the game it starts inherits (the builder reserves none of its own: the
    /// game picks its render thread's core from these itself, host/hos_thread.c hos_reserved_cpus).
    fn allowed_cpus() -> Vec<usize> {
        // SAFETY: a zeroed cpu_set_t for the kernel to fill.
        let mut set: libc::cpu_set_t = unsafe { std::mem::zeroed() };
        // SAFETY: as above, its size given.
        if unsafe { libc::sched_getaffinity(0, std::mem::size_of::<libc::cpu_set_t>(), &raw mut set) } != 0 {
            return Vec::new();
        }
        // SAFETY: CPU_ISSET reads the set filled above.
        (0..libc::CPU_SETSIZE as usize).filter(|&c| unsafe { libc::CPU_ISSET(c, &set) }).collect()
    }

    // ---- the role ----

    fn fd_of(name: &str) -> Option<RawFd> {
        std::env::var(name).ok()?.trim().parse().ok()
    }

    fn map_at(fd: RawFd, at: u64, size: u64, write: bool) -> Result<*mut libc::c_void, String> {
        let prot = if write { libc::PROT_READ | libc::PROT_WRITE } else { libc::PROT_READ };
        let flags = libc::MAP_SHARED | libc::MAP_NORESERVE | if at != 0 { libc::MAP_FIXED_NOREPLACE } else { 0 };
        // SAFETY: a new mapping; MAP_FIXED_NOREPLACE never replaces one.
        let p = unsafe { libc::mmap(at as *mut libc::c_void, size as usize, prot, flags, fd, 0) };
        if p == libc::MAP_FAILED {
            return Err(std::io::Error::last_os_error().to_string());
        }
        if at != 0 && p as u64 != at {
            // SAFETY: the mapping just made elsewhere (a kernel without MAP_FIXED_NOREPLACE).
            unsafe { libc::munmap(p, size as usize) };
            return Err(format!("placed at {p:p}, not {at:#x}"));
        }
        Ok(p)
    }

    /// rp_role.h `rp_role_handles`.
    #[repr(C)]
    struct Handles {
        size: u32,
        version: u32,
        channel: isize,
        guest_fd: isize,
        arena_fd: isize,
        control_fd: isize,
        guest: *mut libc::c_void,
        guest_size: u64,
        arena: *const libc::c_void,
        arena_size: u64,
        control: *mut libc::c_void,
        control_size: u64,
        wake: [*mut libc::c_void; 2 + 2 * layout::SLOTS as usize],
    }

    /// The role (`<builder> renderer-role`): the guest window and the render arena mapped at their addresses, the
    /// control arena anywhere, `longshot_render` loaded and run. Its exit code.
    #[must_use]
    pub fn role_main() -> i32 {
        let chan = fd_of(ENV_CHANNEL);
        let refuse = |why: String| -> i32 {
            eprintln!("render: the renderer role refuses: {why}");
            if let Some(c) = chan {
                send(c, &format!("refuse\nwhy={}\n", one_line(&why)), None);
            }
            3
        };
        let (Some(chan), Some(guest_fd), Some(arena_fd), Some(control_fd)) =
            (chan, fd_of(ENV_GUEST), fd_of(ENV_ARENA), fd_of(ENV_CONTROL))
        else {
            return refuse("its handles are missing (started by hand?)".into());
        };
        let Some(lib) = std::env::var_os(ENV_LIB) else { return refuse("no library named".into()) };
        // (the handles' names out of the environment: nothing the role loads reads them again)
        for n in [ENV_CHANNEL, ENV_GUEST, ENV_ARENA, ENV_CONTROL, ENV_LIB] {
            // SAFETY: the role's one thread, before anything else runs.
            unsafe { std::env::remove_var(n) };
        }
        for fd in [chan, guest_fd, arena_fd, control_fd] {
            // SAFETY: descriptors this process was given.
            unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) };
        }
        // (no shared memory in a core dump: the guest window is 512 GB, and a crash's dump of it held the renderer's
        // end for minutes; the record is the builder's, from its crash block)
        let _ = std::fs::write("/proc/self/coredump_filter", "0x31");
        let guest = match map_at(guest_fd, super::GUEST_BASE, super::GUEST_SIZE, true) {
            Ok(p) => p,
            Err(e) => return refuse(format!("the guest window could not be mapped ({e})")),
        };
        let arena = match map_at(arena_fd, super::ARENA_BASE, super::ARENA_SIZE, false) {
            Ok(p) => p,
            Err(e) => return refuse(format!("the render arena could not be mapped ({e})")),
        };
        let control = match map_at(control_fd, 0, layout::SIZE, true) {
            Ok(p) => p,
            Err(e) => return refuse(format!("the control arena could not be mapped ({e})")),
        };
        let Ok(path) = std::ffi::CString::new(std::os::unix::ffi::OsStrExt::as_bytes(lib.as_os_str())) else {
            return refuse("the library's path".into());
        };
        // SAFETY: a NUL-terminated path; the library stays loaded for the process.
        let h = unsafe { libc::dlopen(path.as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL) };
        if h.is_null() {
            // SAFETY: dlerror's text, read once.
            let e = unsafe { std::ffi::CStr::from_ptr(libc::dlerror()) }.to_string_lossy().into_owned();
            return refuse(format!("{} could not be loaded ({e})", lib.to_string_lossy()));
        }
        // SAFETY: a symbol of the library just loaded.
        let sym = unsafe { libc::dlsym(h, c"longshot_render_main".as_ptr()) };
        if sym.is_null() {
            return refuse("the library has no longshot_render_main".into());
        }
        let handles = Handles {
            size: std::mem::size_of::<Handles>() as u32,
            version: super::ROLE_VERSION,
            channel: chan as isize,
            guest_fd: guest_fd as isize,
            arena_fd: arena_fd as isize,
            control_fd: control_fd as isize,
            guest,
            guest_size: super::GUEST_SIZE,
            arena,
            arena_size: super::ARENA_SIZE,
            control,
            control_size: layout::SIZE,
            wake: [std::ptr::null_mut(); 2 + 2 * layout::SLOTS as usize],
        };
        // SAFETY: rp_role.h's longshot_render_main_fn; the handles live across the call.
        let main: extern "C" fn(*const Handles) -> i32 = unsafe { std::mem::transmute(sym) };
        main(&raw const handles)
    }

    #[cfg(test)]
    mod tests {
        use super::*;

        #[test]
        fn the_control_arena_s_header() {
            let fd = memfd(c"t", layout::SIZE, true).unwrap();
            let c = Control::map(&fd).unwrap();
            // SAFETY: the header page of the mapping.
            let h = unsafe { std::slice::from_raw_parts(c.ptr, 72) };
            assert_eq!(&h[0..4], &layout::MAGIC.to_le_bytes());
            assert_eq!(u64::from_le_bytes(h[8..16].try_into().unwrap()), layout::hash());
            c.mark_gone(layout::SIDE_RENDER);
            let h = unsafe { std::slice::from_raw_parts(c.ptr, 72) };
            assert_eq!(&h[32..40], &[0, 0, 0, 0, 1, 0, 0, 0]);
        }

        #[test]
        fn a_read_only_arena_refuses_a_write_mapping() {
            let fd = memfd(c"t", 1 << 20, true).unwrap();
            let ro = read_only(&fd).unwrap();
            assert!(map_at(ro.as_raw_fd(), 0, 1 << 20, true).is_err());
            assert!(map_at(ro.as_raw_fd(), 0, 1 << 20, false).is_ok());
        }

        #[test]
        fn messages() {
            let m = "ready\nimport=host\ndevice=NVIDIA GeForce RTX 3090\n";
            assert_eq!(kind(m), "ready");
            assert_eq!(value(m, "import"), Some("host"));
            assert_eq!(value(m, "device"), Some("NVIDIA GeForce RTX 3090"));
            assert_eq!(value(m, "dev"), None);
            assert_eq!(one_line("a\nb"), "a b");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_font_pack_s_layout() {
        // (gpu/proc/rp_font_pack.h reads it: tests/rp_font_pack_test.c reads one this wrote)
        let p = font_pack(&[("Pack/ZsDic.pack.zs".into(), vec![1, 2, 3]), ("Font2/Scalable/A.bfotf.zs".into(), vec![9; 9])]);
        assert_eq!(&p[..8], b"LSFONTS1");
        assert_eq!(u64::from_le_bytes(p[8..16].try_into().unwrap()), 2);
        assert_eq!(u64::from_le_bytes(p[16..24].try_into().unwrap()), 18);
        assert_eq!(u64::from_le_bytes(p[24..32].try_into().unwrap()), 3);
        assert_eq!(&p[32..50], b"Pack/ZsDic.pack.zs");
        assert_eq!(&p[56..59], &[1, 2, 3]);
        assert_eq!(p.len() % 8, 0);
        assert_eq!(p.len(), 16 + 16 + 24 + 8 + 16 + 32 + 16);
        assert!(is_font_file("Font2/Scalable/ClarimoUDPE-Regular.Nin_Ounce_NVN2.bfotf.zs"));
        assert!(is_font_file("Pack/ZsDic.pack.zs"));
        assert!(!is_font_file("Font2/Scalable/../../Pack/Other.bfotf.zs"));
        assert!(!is_font_file("Pack/Actor.pack.zs"));
    }

    #[test]
    fn the_layout_s_numbers() {
        // (rp_shared.h: the header's page, 16 of the shared state, 16 of the window's input, 128 slots of 128 bytes,
        // 128 payloads of 64 KB, invalidate_quick's three mark tables, then the 64 KB of published values)
        assert_eq!(layout::INPUT_OFF, 4096 + 16 * 4096);
        assert_eq!(layout::PAYLOAD_OFF, 151552);
        assert_eq!(layout::SIZE, 151552 + 128 * 65536 + 3 * (1 << 24) + 65536 + (2 << 20) + (128 << 10) + (128 << 20) + 4096);
        assert_eq!(layout::PAYLOAD_OFF % layout::PAGE, 0);
    }

    #[test]
    fn cpu_lists() {
        assert_eq!(cpu_ranges(&[0, 1, 2, 3, 8, 10, 11]), "0-3,8,10-11");
        assert_eq!(cpu_ranges(&[5]), "5");
        assert_eq!(cpu_ranges(&[]), "");
    }

    #[test]
    fn the_switch_s_words() {
        use std::ffi::OsStr;
        assert!(asked(Some(OsStr::new("1"))) && asked(Some(OsStr::new("On"))));
        // (on by default: unset or empty tries the split; only an off word turns it off)
        assert!(asked(None) && asked(Some(OsStr::new(""))));
        assert!(!asked(Some(OsStr::new("0"))) && !asked(Some(OsStr::new("Off"))) && !asked(Some(OsStr::new(" no "))));
    }

    #[test]
    fn the_role_is_given_none_of_the_game_s_handles() {
        let mut c = std::process::Command::new("/nonexistent/longshot-game");
        c.env("LONGSHOT_PADS_FD", "5").env("LONGSHOT_BUILDER_CHANNEL", "6,7").env("RX_VK_ASYNC", "1");
        c.env("HOS_SANDBOX", "0");
        let s = Spec::of(&c);
        let names: Vec<_> = s.env.iter().map(|(k, _)| k.to_string_lossy().into_owned()).collect();
        assert!(names.contains(&"RX_VK_ASYNC".to_owned()));
        assert!(
            !names.iter().any(|n| n == "LONGSHOT_PADS_FD" || n == "LONGSHOT_BUILDER_CHANNEL" || n == "HOS_SANDBOX")
        );
        assert!(!s.confine);
        assert!(s.lib.ends_with(LIB_NAME) || std::env::var_os(ENV_LIB).is_some());
    }
}
