//! The C declarations of `host/game_host.h`, as the game side calls them.
//!
//! **A stand-in.** The header does not exist yet: the `game/` boundary pull request writes it. These are what it will
//! hold for the game side's Rust, by the names and shapes below; a function the host has today under another name (or
//! as a `static inline`, which Rust cannot call) gets an out-of-line `game_host_*` there. When the header lands, this
//! file is checked against it (or generated from it) and nothing else in the game side changes.
//!
//! Every function here may be called from any thread unless its comment says otherwise. None of them unwinds.

use core::ffi::{c_char, c_double, c_int, c_void};

use crate::ctx::Ctx;

/// `GameCallMore` of `game.h`: what a call made as the game's own code makes it adds (x8, LR, the float results).
#[repr(C)]
#[derive(Debug)]
pub struct GameCallMore {
    /// Whether `x8` is given.
    pub set_x8: c_int,
    /// AAPCS64's indirect result: the address the callee writes a returned record to.
    pub x8: u64,
    /// Whether `lr` is given.
    pub set_lr: c_int,
    /// The return address the callee sees.
    pub lr: u64,
    /// Not null: the callee's s0 (the low 32 bits of v0) after the call.
    pub s0: *mut f32,
    /// Not null: the callee's s1 after the call.
    pub s1: *mut f32,
}

/// The controller as the game reads it, `GameHostPad` (`ModRtPad` of the mod API's C).
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct GameHostPad {
    /// 1 when a controller is connected.
    pub connected: c_int,
    /// The buttons held, one bit each by the API's button order (`a` = bit 0 ... `dpadDown` = bit 15).
    pub buttons: u32,
    /// Left x, left y, right x, right y, each -1 to 1.
    pub stick: [f32; 4],
}

/// One menu choice of an input recording's (`MovieMenu` of host/input_movie.h).
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct MovieMenu {
    /// The frame it is at.
    pub f: u32,
    /// 1 a focus change, 2 an item choice.
    pub kind: u8,
    /// Whether a replay took it.
    pub used: u8,
    /// The menu screen.
    pub screen: u64,
    /// A focus change's button.
    pub button: u64,
    /// An item choice's key, NUL-ended.
    pub key: [c_char; 64],
}

const _: () = {
    assert!(core::mem::offset_of!(MovieMenu, screen) == 8);
    assert!(core::mem::offset_of!(MovieMenu, key) == 24);
    assert!(core::mem::size_of::<MovieMenu>() == 88);
};

/// A folder of the game's, for [`game_host_dir`].
pub mod dir {
    /// The RomFS folder the game is served from (`hos_romfs_dir`), when it is a folder.
    pub const ROMFS: i32 = 0;
    /// The saves' folder (`hos_user_dir`).
    pub const USER: i32 = 1;
    /// The game folder (where the executable is).
    pub const GAME: i32 = 2;
    /// The player's mods folder.
    pub const MODS: i32 = 3;
    /// The game folder's `cache/`.
    pub const CACHE: i32 = 4;
    /// The installed system mods, `system_mods/`.
    pub const SYSTEM_MODS: i32 = 5;
}

/// A file of the host's RomFS index, opened (`HosRomfsFile`).
#[repr(C)]
pub struct HosRomfsFile {
    _opaque: [u8; 0],
}

/// What `hos_romfs_list` calls for each entry of a folder.
pub type HosRomfsVisit = unsafe extern "C" fn(arg: *mut c_void, name: *const c_char, is_dir: c_int, size: u64);

/// What `game_host_net_poll` hands back: one event of a connection of the network engine.
#[repr(C)]
#[derive(Debug)]
pub struct GameHostNetEvent {
    /// The connection's handle.
    pub link: u64,
    /// What happened: 1 opened, 2 a message, 3 closed, 4 failed, 5 an HTTP answer.
    pub kind: c_int,
    /// An HTTP answer's status, a close's code.
    pub status: c_int,
    /// A message's or an answer's bytes (the engine's; freed with `game_host_net_event_free`).
    pub data: *const u8,
    /// Their length.
    pub len: usize,
    /// 1 when a message is text.
    pub text: c_int,
}

unsafe extern "C" {
    // ---- guest memory ----

    /// `hos_guest_range` out of line: a host pointer to the `n` guest bytes at `a`, or null when any of them is
    /// outside the guest window (or the range wraps).
    pub fn game_host_guest_range(a: u64, n: u64) -> *mut c_void;
    /// `hos_sys_alloc` (host/hos_mem.c): `size` bytes of guest memory from the system region, aligned to `align`,
    /// zeroed, never freed; 0 when the region is full.
    pub fn hos_sys_alloc(size: u64, align: u64) -> u64;
    /// What `recomp_store*` does after a store: the soft write watch's marks on the pages of the range's first and
    /// last byte (`A64_MARK`), so the renderer and the watches see a write the game side made.
    pub fn game_host_mark(a: u64, n: u64);

    // ---- calling guest code ----

    /// 1 when this build has a game function at `fn`.
    pub fn game_has(fn_addr: u64) -> c_int;
    /// Calls the game's function at `fn` (`game.h`'s rules: a guest thread only, its own context or null for the
    /// calling thread's, up to 8 arguments). 1 when it ran.
    pub fn game_call(c: *mut Ctx, fn_addr: u64, sp: u64, nargs: c_int, args: *const u64, ret: *mut u64) -> c_int;
    /// `game_call` with what `more` adds.
    pub fn game_call_more(
        c: *mut Ctx,
        fn_addr: u64,
        sp: u64,
        nargs: c_int,
        args: *const u64,
        ret: *mut u64,
        more: *const GameCallMore,
    ) -> c_int;
    /// Runs the game's function at `fn` on `c` as the lifted call would (`game.h`): with the registers as they are, and
    /// left as it leaves them; a virtual core taken back for it when the thread gave its own up. `c` must be the calling
    /// guest thread's own context, as for `game_call`. 1 when it ran; 0 refused (no such function, not a guest thread,
    /// another thread's context).
    pub fn game_run(c: *mut Ctx, fn_addr: u64) -> c_int;
    /// The calling guest thread's context (`hos_ctx`), null on a thread that is no guest thread.
    pub fn game_host_ctx() -> *mut Ctx;
    /// The thread's `hos_site_callee` (a `_Thread_local` of the host's, which Rust cannot name): what a replace
    /// site's hook stored before its callback.
    pub fn game_host_site_callee() -> u64;
    /// Sets the thread's `hos_site_callee`.
    pub fn game_host_set_site_callee(callee: u64);

    // ---- the runtime's exact float helpers (builder/rt/a64_fp.c) ----

    /// `addend + a * b` rounded once, single precision, as the lifted code computes it (FPCR's FZ and DN read from `c`,
    /// Arm's NaNs): bits in (the low 32 of each), bits out. Reads only `c`'s FPCR.
    pub fn recomp_fpe_fma32(c: *mut Ctx, a: u64, b: u64, addend: u64) -> u64;
    /// `a / b`, single precision, as `recomp_fpe_fma32`.
    pub fn recomp_fpe_div32(c: *mut Ctx, a: u64, b: u64) -> u64;

    // ---- the named locations ----

    /// The build's named locations (`host/game/game.h`): the names, null-terminated, and their addresses in `*at`, one
    /// each, both alive for the whole run; null (and `*at` null) for a build without the table.
    pub fn hos_locations_resolved(at: *mut *const u64) -> *const *const c_char;

    // ---- the host's features on the game's sites ----

    /// host/mouse_native.c: the native mouse look, given the player camera before its update.
    pub fn hos_mouse_camera(cam: u64);
    /// host/prompts.c: the button prompts, given a text box before the game draws it.
    pub fn hos_prompts_text_draw(text_box: u64);
    /// host/prompts.c: the same, given a text box before its layout reads its status.
    pub fn hos_prompts_text_layout(text_box: u64);
    /// host/prompts.c: the same, given FreeType's glyph slot before it is rendered.
    pub fn hos_prompts_glyph(slot: u64);
    /// host/rx_backend.c: the temporal upscalers' camera jitter for the projection at guest address `projection`, in
    /// clip space: 1 with it in `out` (two floats), 0 when none is added this frame.
    pub fn hos_dlss_jitter_clip(projection: u64, out: *mut f32) -> c_int;

    // ---- the host's C site callbacks (a site's `Handler::C`): 1 when it made the call or took the branch, 0 not ----

    /// host/hos_zstd.c: `zstd.stream`'s decode on the host's libzstd (x0 its result when it did the call).
    pub fn hos_zstd_stream(c: *mut Ctx) -> c_int;
    /// host/hos_zstd.c: `zstd.frames`' whole-buffer decode.
    pub fn hos_zstd_frames(c: *mut Ctx) -> c_int;
    /// host/oot_sites.c: `render.sceneFormat`, RGBA16F in place of R11G11B10F while Native HDR asks for it.
    pub fn hos_site_scene_format(c: *mut Ctx) -> c_int;
    /// host/oot_sites.c: `dynres.fixedPath`, the branch to the fixed path taken while the host holds it.
    pub fn hos_site_dynres_fixed_path(c: *mut Ctx) -> c_int;
    /// host/oot_sites.c: `dynres.dynamicFrame`, a frame of the dynamic path counted.
    pub fn hos_site_dynres_dynamic_frame(c: *mut Ctx) -> c_int;
    /// host/oot_sites.c: `dynres.fixedScale`, the fixed path's scale.
    pub fn hos_site_dynres_fixed_scale(c: *mut Ctx) -> c_int;
    /// host/oot_sites.c: `render.fixedScaleApply`, a recompute asked for while the 3D's scale is not the chosen one.
    pub fn hos_site_fixed_scale_apply(c: *mut Ctx) -> c_int;
    /// host/oot_sites.c: `render.fixedScaleFlags`, the resolution object for the host, the hardcoded scales' bits off.
    pub fn hos_site_fixed_scale_flags(c: *mut Ctx) -> c_int;

    // ---- waits, virtual cores and the scheduling trace (host/hos_thread.c, host/hos_chain.c) ----

    /// 1 when this system has a wait on a word (WaitOnAddress).
    pub fn hos_wait_bound() -> c_int;
    /// Waits while `*word` is `expected`, until a wake or `ms` milliseconds.
    pub fn hos_wait_on(word: *const u32, expected: u32, ms: u32);
    /// Wakes every waiter on `word`.
    pub fn hos_wake_all(word: *const u32);
    /// The calling guest thread gives its virtual core up for a block: 1 when it held one (then [`hos_vcore_back`]).
    pub fn hos_vcore_away() -> c_int;
    /// The calling guest thread takes a virtual core back after a block.
    pub fn hos_vcore_back();
    /// Whether `HOS_CHAIN` records (an `int` the host writes: atomic here, read relaxed as its `volatile` reads are) (a diagnostic trace of the guest threads' blocks and wake-ups).
    pub static hos_chain_on: core::sync::atomic::AtomicI32;
    /// One event of that trace: `kind` (`HOS_CHAIN_*`), its key, the LR (0: the calling context's).
    pub fn hos_chain_note(kind: c_int, key: u64, lr: u64);
    /// A guest sleep the host did not make itself, for the FPS counter's Breakdown.
    pub fn hos_note_slept(ns: i64);

    // ---- the A/B within a run (host/hos_ab.c) and the control bridge (host/control.c) ----

    /// The A/B's side now: -1 none (or its warm-up), 0 the switches' normal values, 1 the A/B's.
    pub static hos_ab_side_now: core::sync::atomic::AtomicI32;
    /// A switch's value on `side`: `normal` unless the A/B names the switch and `side` is 1. `name` is looked up by its
    /// address, so it must be a string that lives as long as the run.
    pub fn hos_ab_value_at(name: *const c_char, normal: c_int, side: c_int) -> c_int;
    /// 1 once the control bridge runs.
    pub static hos_control_on: core::sync::atomic::AtomicI32;

    // ---- the log, the clock, the build ----

    /// `hos_log_at`: one line of the log at a level (`HOS_LOG_ERROR` 0 ... `HOS_LOG_TRACE` 4), printf-style.
    pub fn hos_log_at(level: c_int, fmt: *const c_char, ...);
    /// The host's monotonic clock in nanoseconds.
    pub fn hos_now_ns() -> i64;
    /// The calling thread's CPU time in nanoseconds (Linux `CLOCK_THREAD_CPUTIME_ID`, Windows
    /// `QueryThreadCycleTime` scaled), the wall clock where neither is had.
    pub fn game_host_thread_cpu_ns() -> i64;
    /// The calling thread's major page faults so far, or -1 where they are not counted (Windows).
    pub fn game_host_major_faults() -> i64;
    /// The game's presents so far (`hos_present_count`): the log's frame number.
    pub fn game_host_present_count() -> i64;
    /// `"<release> (source <fingerprint>)"`.
    pub fn hos_version() -> *const c_char;
    /// Main's guest address (the generated image.c), 0 when the build has no main.
    pub static hos_main_base: u64;
    /// Main's size in bytes.
    pub static hos_main_size: u64;
    /// The end of main's code (its read-only data starts there).
    pub static hos_main_code_end: u64;
    /// The game's main build id, in hex (`hos_main_build_id`).
    pub fn game_host_build_id() -> *const c_char;
    /// A folder of the game's ([`dir`]), UTF-8, or null when this run has none.
    pub fn game_host_dir(which: c_int) -> *const c_char;
    /// An environment switch's value (UTF-8), or null when it is not set. Switches have a row in
    /// `gpu/vk/switches.def`.
    pub fn game_host_switch(name: *const c_char) -> *const c_char;

    // ---- options ----

    /// The host's or the renderer's option of that id (`rx_option`): the renderer's own rows, which stay numbered.
    pub fn rx_option(id: c_int, otherwise: c_int) -> c_int;
    /// The options file should be written again: a setting kept in it changed without the menu (a mod set it).
    pub fn game_host_options_changed();

    // ---- input ----

    /// Presses for the game, as the input movie's text writes them (`"0:A/200"`): `hos_hid_tap`.
    pub fn hos_hid_tap(presses: *const c_char);
    /// Starts (1) or stops (0) recording what the player holds each time the game reads the controller.
    pub fn game_host_pad_watch(on: c_int);
    /// The player's controller as the game last read it, before any mod: 1; 0 not read since watching; -1 torn.
    pub fn game_host_pad_read(out: *mut GameHostPad) -> c_int;
    /// What the game reads until the next call: `pad` when `replace`, the buttons in `consume` taken away.
    pub fn game_host_pad_publish(replace: c_int, pad: *const GameHostPad, consume: u32);
    /// A button held for the game until `until_ns`: added to what it had (`exact` 0), or exactly then (1; 0 not held).
    pub fn game_host_pad_press(button: c_int, until_ns: i64, exact: c_int);
    /// Whether a key, by a keybind's name (`"F6"`, `"A"`, `"Space"`), is down for the game's window: 1, 0, or -1 an
    /// unknown name.
    pub fn game_host_key_down(name: *const c_char) -> c_int;
    /// Whether the player's input is not the game's now (the Insert menu, a mod's window, the window not in front).
    pub fn game_host_input_taken() -> c_int;
    /// A rumble: strength 0 to 1 (before the player's Vibration setting), for `ms`; 0 ends one.
    pub fn game_host_rumble(strength: c_double, ms: c_int);
    /// The mouse's movement since the last call, taken from the game's mouse look: 1 when it is captured.
    pub fn game_host_pointer_take(dx: *mut c_double, dy: *mut c_double) -> c_int;
    /// A mod's pointer capture holds the mouse (1), or gives it back to the mouse look (0).
    pub fn game_host_pointer_hold(on: c_int);

    /// host/nn_hid.c: the Debug tools' flight input, the axes as 16-bit fields (right, forward, up from bit 0).
    pub fn hos_flight_input() -> u64;
    /// host/nn_hid.c: the free camera's input, its axes as 16-bit fields, and its height key in `*height`.
    pub fn hos_free_camera_input(height: *mut c_int) -> u64;
    /// host/nn_hid.c: 1 while the left stick as the game got it is pushed (the player steers Link).
    pub fn hos_move_stick_held() -> c_int;
    /// host/nn_hid.c: a stick from the host (left x, y, right x, y; +-32767) until `hold_ms` from now, the latest call's.
    pub fn hos_hid_stick(lx: c_int, ly: c_int, rx: c_int, ry: c_int, hold_ms: c_int);
    /// host/nn_hid.c: a drag in screen pixels, as the camera's mouse turns a stick (the right one when `right`).
    pub fn hos_hid_drag(dx: c_int, dy: c_int, right: c_int);
    /// host/nn_hid.c: every held toggle let go.
    pub fn hos_input_clear_toggles();

    // ---- input recordings (host/input_movie.c) ----

    /// 1 while a recording is recorded or played.
    pub fn hos_input_movie_active() -> c_int;
    /// 1 while a recording is played (started, not over).
    pub fn hos_input_movie_playing() -> c_int;
    /// The Debug tools' action to take at Link's update, given the live one (0 none); `*dropped` 1 when a playback took
    /// the live one away.
    pub fn hos_input_movie_action(live: c_int, dropped: *mut c_int) -> c_int;
    /// The action the game took, recorded (0 none).
    pub fn hos_input_movie_action_taken(a: c_int);
    /// Link's position after his update: 1 with `to` when he is to be put back there.
    pub fn hos_input_movie_link(pos: *const f32, to: *mut f32) -> c_int;
    /// A stand-in (hos.h): the game clock in 60ths while a recording runs, else -1.
    pub fn hos_input_movie_clock() -> c_double;
    /// Recording: a menu choice of the mouse's (kind 1 a focus change, `button`; 2 an item choice, `key`).
    pub fn hos_input_movie_menu(kind: c_int, screen: u64, button: u64, key: *const c_char);
    /// Playing: the next of the recording's menu choices for this screen at this frame (1, `*out`), else 0.
    pub fn hos_input_movie_menu_take(screen: u64, out: *mut MovieMenu) -> c_int;
    /// Whether the choice taken was given (1) or not met (0).
    pub fn hos_input_movie_menu_done(met: c_int);

    // ---- the mouse in the game's menus (host/display.c) ----

    /// One of the game's menus is open this frame: the free mouse is its.
    pub fn hos_mouse_game_menu();
    /// Frames go on with none of the game's menus open.
    pub fn hos_mouse_game_menu_gone();
    /// The wheel's notches since the last call, for a screen that takes only the wheel.
    pub fn hos_mouse_wheel_take() -> c_int;
    /// The free mouse over the game's menus: 1 shown, 2 hidden (the wheel only), 0 not the game's (and nothing).
    pub fn hos_mouse_game_pointer(
        x: *mut c_int,
        y: *mut c_int,
        w: *mut c_int,
        h: *mut c_int,
        pressed: *mut u32,
        wheel: *mut c_int,
    ) -> c_int;
    /// A stand-in (hos.h): 1 while the left mouse button is held.
    pub fn hos_mouse_left_held() -> c_int;

    // ---- the RomFS the host indexes ----

    /// 1 once the host's RomFS index is read.
    pub fn hos_romfs_ready() -> c_int;
    /// A file's size: 1, or 0 when there is none.
    pub fn hos_romfs_stat(rel: *const c_char, size: *mut u64) -> c_int;
    /// A file read whole, at most `limit` bytes (malloc'd, freed with `game_host_free`); null when none or larger.
    pub fn hos_romfs_read(rel: *const c_char, n: *mut usize, limit: usize) -> *mut u8;
    /// The entries of a folder, each given to `fn`: 1, or 0 when there is no such folder.
    pub fn hos_romfs_list(rel: *const c_char, visit: HosRomfsVisit, arg: *mut c_void) -> c_int;
    /// Opens a file for reading in parts, null when none.
    pub fn hos_romfs_open(rel: *const c_char) -> *mut HosRomfsFile;
    /// A file's size.
    pub fn hos_romfs_file_size(f: *const HosRomfsFile) -> u64;
    /// `n` bytes at `off` into `buf`: how many, or -1.
    pub fn hos_romfs_file_read(f: *mut HosRomfsFile, off: u64, buf: *mut c_void, n: u64) -> i64;
    /// Closes it.
    pub fn hos_romfs_file_close(f: *mut HosRomfsFile);
    /// The first `n` bytes of a file (fewer when it is shorter) into `buf`: how many, or -1 when there is no such
    /// file; `*size` its size when `size` is not null.
    pub fn hos_romfs_head(rel: *const c_char, buf: *mut c_void, n: usize, size: *mut u64) -> i64;
    /// host/zs.c: a `.zs` file of the RomFS read and decoded whole (with the game's dictionaries), at most `limit` bytes
    /// decoded (malloc'd, freed with `game_host_free`; `*n` its size); null when none, larger, or not zstd.
    pub fn hos_zs_read_romfs(rel: *const c_char, n: *mut usize, limit: usize) -> *mut u8;
    /// Frees what the host allocated for the game side (`free`).
    pub fn game_host_free(p: *mut c_void);

    // ---- files ----

    /// `hos_atomic_write`: `<path>.hosnew` written, flushed and moved over `path`. 1, or 0.
    pub fn game_host_atomic_write(path: *const c_char, data: *const c_void, size: usize) -> c_int;

    /// host/nn_fs.c: a host path's part under the RomFS folder (a pointer into `path`), null when it is not in it.
    pub fn hos_fs_romfs_rel(path: *const c_char) -> *const c_char;
    /// host/nn_fs.c: the host path a game path (`content:/...`) is read from, with the mods', the overlay's and the
    /// mounted game files' precedence, into `out` (`cap` bytes): 1, or 0 for an unknown mount.
    pub fn hos_fs_resolve_read(guest: *const c_char, out: *mut c_char, cap: usize) -> c_int;

    // ---- the network engine (the broker's, or a thread of the game's) ----

    /// 1 when the network engine runs.
    pub fn game_host_net_available() -> c_int;
    /// Opens a WebSocket (`kind` 1) or an HTTPS request (2) to `url` for `owner` (a mod's id), with `headers` as
    /// JSON and `body`; a handle > 0, or 0 refused (why in `why`).
    pub fn game_host_net_open(
        owner: *const c_char,
        kind: c_int,
        url: *const c_char,
        headers: *const c_char,
        body: *const u8,
        body_len: usize,
        why: *mut c_char,
        why_cap: usize,
    ) -> u64;
    /// Opens a local endpoint (`ipc`: a Unix socket or a Windows pipe, one the system mods declare): a handle, or 0.
    pub fn game_host_ipc_open(owner: *const c_char, endpoint: *const c_char, why: *mut c_char, why_cap: usize) -> u64;
    /// Sends on a connection: 1, or 0 when it is gone or its queue is full.
    pub fn game_host_net_send(link: u64, data: *const u8, len: usize, text: c_int) -> c_int;
    /// Closes a connection (its close event still comes).
    pub fn game_host_net_close(link: u64);
    /// The next event of any connection: 1 with it in `out`, 0 none.
    pub fn game_host_net_poll(out: *mut GameHostNetEvent) -> c_int;
    /// Frees an event's data.
    pub fn game_host_net_event_free(ev: *mut GameHostNetEvent);

    // ---- the button prompts and images (the content layer's) ----

    /// `hos_prompts_romfs`: the button prompts' file for a RomFS path by its key (lower case, '/'), written into `out`
    /// (`cap` bytes, UTF-8, NUL-ended): 1 with one, 0 none. `mod_file`: a mod's file for the path (UTF-8), or null.
    pub fn hos_prompts_romfs(key: *const c_char, mod_file: *const c_char, out: *mut c_char, cap: usize) -> c_int;
    /// One 4x4 block of RGBA8 (`rgba`: 64 bytes, rows top first) as BC7 into `out` (16 bytes), by bc7enc with the
    /// settings the C texture writer used (`srgb` 1: perceptual weights, 0: linear). Any thread.
    pub fn game_host_bc7_block(rgba: *const u8, srgb: c_int, out: *mut u8);
}
