//! The host's side of the game boundary, as Rust: what `host/game_host.h` gives the game (game/DESIGN.md).
//!
//! The game side calls the host only through this crate. [`ffi`] has the C declarations; the modules below wrap
//! each in a function that is safe to call, so the rest of the game side holds no `extern` block and no `unsafe` for
//! the host. Guest memory itself is the `guest` crate's: this one hands it only addresses and host pointers.
//!
//! With the feature `fake`, the same functions talk to [`fake`], an in-process stand-in host (guest memory in
//! buffers, a log kept in memory, a clock the test sets), for game-free tests. The game never builds with it.
//!
//! **A stand-in.** `game_host.h` is written by the `game/` boundary pull request. Until it lands, [`ffi`] is a
//! hand-written mirror of what it will hold; game/README.md lists each such stand-in.
#![allow(unsafe_code)]

pub mod ctx;
pub mod ffi;
#[cfg(feature = "fake")]
pub mod fake;

pub use ctx::Ctx;

use std::ffi::{CStr, CString, c_char};

/// A Rust string as a C string, its interior NULs dropped (a log line, a path, a name never holds one on purpose).
#[cfg_attr(feature = "fake", allow(dead_code))]
fn c_string(s: &str) -> CString {
    CString::new(s.replace('\0', "")).unwrap_or_default()
}

/// A C string the host owns as a Rust string (lossy for bytes that are not UTF-8), `None` for null.
#[cfg(not(feature = "fake"))]
fn host_str(p: *const c_char) -> Option<String> {
    if p.is_null() {
        return None;
    }
    // SAFETY: the host returns null or a NUL-terminated string that lives at least until the next call of the same
    // function; it is copied out at once.
    Some(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned())
}

/// Guest memory: the host's window over the guest's address space.
pub mod mem {
    use core::ptr::NonNull;

    /// A host pointer to the `len` guest bytes at `addr`, or `None` when any of them is outside the guest window
    /// (or the range wraps). The pointer is valid for the whole run: the window is mapped once and never moves.
    #[must_use]
    pub fn range(addr: u64, len: u64) -> Option<NonNull<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host checks the range and returns null or a pointer into its mapped window.
            NonNull::new(unsafe { crate::ffi::game_host_guest_range(addr, len) }.cast::<u8>())
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::range(addr, len)
        }
    }

    /// `size` bytes of guest memory from the system region (`hos_sys_alloc`), aligned to `align`, zeroed and never
    /// freed: its guest address, or `None` when the region is full. For what lives as long as the run and the game
    /// reads (a table the lifted code follows, strings an event reads after its request returns).
    #[must_use]
    pub fn sys_alloc(size: u64, align: u64) -> Option<u64> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host takes its own lock.
            let a = unsafe { crate::ffi::hos_sys_alloc(size, align) };
            (a != 0).then_some(a)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::sys_alloc(size, align)
        }
    }

    /// Frees memory the host's C allocated and handed to the game side (a data rule's table the C published).
    ///
    /// # Safety
    ///
    /// `p` must be null or come from the host's allocator, and must not be used again.
    pub unsafe fn free_host(p: *mut core::ffi::c_void) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: the caller's contract.
        unsafe {
            crate::ffi::game_host_free(p);
        }
        #[cfg(feature = "fake")]
        let _ = p;
    }

    /// Marks the pages of a range the game side wrote, as the lifted code's stores do, so the renderer's write
    /// watch and the control bridge's watches see it.
    pub fn mark(addr: u64, len: u64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a store of two bytes into the host's mark table, for any address.
        unsafe {
            crate::ffi::game_host_mark(addr, len);
        }
        #[cfg(feature = "fake")]
        crate::fake::mark(addr, len);
    }
}

/// Calling the game's own functions.
pub mod call {
    use crate::Ctx;

    /// What a call made with [`game_call_more`] gives back.
    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    pub struct CallResult {
        /// x0 after the call.
        pub x0: u64,
        /// s0 (the low 32 bits of v0) after the call.
        pub s0: f32,
        /// s1 after the call.
        pub s1: f32,
    }

    /// Whether this build has a game function at `fn_addr`.
    #[must_use]
    pub fn has(fn_addr: u64) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a lookup in the host's function table.
            unsafe { crate::ffi::game_has(fn_addr) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::has_function(fn_addr)
        }
    }

    /// Calls the game's function at `fn_addr` with up to 8 integer arguments; its x0, or `None` when the host
    /// refused (no such function, not a guest thread, another thread's context, too many arguments).
    ///
    /// # Safety
    ///
    /// `ctx` must be null (the calling thread's own context) or the calling guest thread's own context, as the lifted
    /// code handed it to the hook making the call, and not borrowed elsewhere for the call's length: the host
    /// writes it and puts every register back afterwards.
    pub unsafe fn game_call(ctx: *mut Ctx, fn_addr: u64, sp: u64, args: &[u64]) -> Option<u64> {
        if args.len() > 8 {
            return None;
        }
        #[cfg(not(feature = "fake"))]
        {
            let mut ret = 0u64;
            // SAFETY: the caller's contract for ctx; args points at args.len() values, and ret is ours.
            let ran = unsafe {
                crate::ffi::game_call(ctx, fn_addr, sp, args.len() as i32, args.as_ptr(), &raw mut ret)
            };
            (ran != 0).then_some(ret)
        }
        #[cfg(feature = "fake")]
        {
            let _ = sp;
            crate::fake::call(ctx, fn_addr, args).map(|r| r.x0)
        }
    }

    /// [`game_call`], with x8 and the link register as the game's own caller gives them, and s0 and s1 back.
    ///
    /// # Safety
    ///
    /// As [`game_call`].
    pub unsafe fn game_call_more(
        ctx: *mut Ctx,
        fn_addr: u64,
        sp: u64,
        args: &[u64],
        x8: Option<u64>,
        lr: Option<u64>,
    ) -> Option<CallResult> {
        if args.len() > 8 {
            return None;
        }
        #[cfg(not(feature = "fake"))]
        {
            let (mut s0, mut s1, mut ret) = (0f32, 0f32, 0u64);
            let more = crate::ffi::GameCallMore {
                set_x8: i32::from(x8.is_some()),
                x8: x8.unwrap_or(0),
                set_lr: i32::from(lr.is_some()),
                lr: lr.unwrap_or(0),
                s0: &raw mut s0,
                s1: &raw mut s1,
            };
            // SAFETY: the caller's contract for ctx; every pointer is to a local that outlives the call.
            let ran = unsafe {
                crate::ffi::game_call_more(ctx, fn_addr, sp, args.len() as i32, args.as_ptr(), &raw mut ret, &raw const more)
            };
            (ran != 0).then_some(CallResult { x0: ret, s0, s1 })
        }
        #[cfg(feature = "fake")]
        {
            let _ = (sp, x8, lr);
            crate::fake::call(ctx, fn_addr, args)
        }
    }

    /// Runs the game's function at `fn_addr` on `ctx` as the lifted call would: with the context's registers as they
    /// are (the arguments, x8 and LR the caller set), and left as the function leaves them, nothing put back. `false`
    /// when the host refused (no such function, not a guest thread, another thread's context).
    ///
    /// # Safety
    ///
    /// `ctx` must be the calling guest thread's own context, as the lifted code handed it to the hook making the call,
    /// and not borrowed elsewhere for the call's length: the function writes it.
    pub unsafe fn run_on(ctx: *mut Ctx, fn_addr: u64) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the caller's contract for ctx.
            unsafe { crate::ffi::game_run(ctx, fn_addr) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::run(ctx, fn_addr)
        }
    }

    /// The stack pointer of the calling guest thread's own context, `None` on a thread that is no guest thread: where
    /// code outside a hook (a frame phase's callback) puts what a call it makes reads from below the stack.
    #[must_use]
    pub fn own_thread_sp() -> Option<u64> {
        #[cfg(not(feature = "fake"))]
        {
            let c = current_ctx();
            if c.is_null() {
                return None;
            }
            // SAFETY: c is this thread's own context (the host's thread-local), alive while the thread is; no lifted code
            // runs on this thread while this host code does, and no other thread writes another's registers. Volatile:
            // one read of the field, no reference made.
            Some(unsafe { core::ptr::read_volatile(&raw const (*c).x[31]) })
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::own_sp()
        }
    }

    /// The calling guest thread's own context, null on a thread that is no guest thread.
    #[must_use]
    pub fn current_ctx() -> *mut Ctx {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's thread-local pointer.
            unsafe { crate::ffi::game_host_ctx() }
        }
        #[cfg(feature = "fake")]
        {
            core::ptr::null_mut()
        }
    }

    /// The function the thread's last replace-site hook stored (`hos_site_callee`).
    #[must_use]
    pub fn site_callee() -> u64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's thread-local.
            unsafe { crate::ffi::game_host_site_callee() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::site_callee()
        }
    }

    /// Puts the thread's `hos_site_callee` back (a handler chain does, before each handler and the site's callback).
    pub fn set_site_callee(callee: u64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: writes the host's thread-local.
        unsafe {
            crate::ffi::game_host_set_site_callee(callee);
        }
        #[cfg(feature = "fake")]
        crate::fake::set_site_callee(callee);
    }
}

/// Single-precision arithmetic exactly as the lifted code does it (the runtime's helpers the lift falls back to), for a
/// hook that stands in for a guest float instruction: the value and its NaNs are Arm's, under the thread's FPCR.
pub mod fpe {
    use crate::Ctx;

    /// `addend + a * b` rounded once (FPMulAdd; NaNs in the order addend, a, b), each a float's bits. A multiply is this
    /// with a zero addend of the product's sign.
    #[must_use]
    pub fn fma32(ctx: &Ctx, a: u32, b: u32, addend: u32) -> u32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the helper reads the context's FPCR and nothing else of it (A64_NOESC, no write); ctx is borrowed
            // for the call.
            let r = unsafe {
                crate::ffi::recomp_fpe_fma32(core::ptr::from_ref(ctx).cast_mut(), a.into(), b.into(), addend.into())
            };
            r as u32
        }
        #[cfg(feature = "fake")]
        {
            // (the host's fused multiply-add: Arm's NaNs and flush-to-zero are not modelled in tests)
            let _ = ctx;
            f32::from_bits(a).mul_add(f32::from_bits(b), f32::from_bits(addend)).to_bits()
        }
    }

    /// `a / b`, each a float's bits, as [`fma32`].
    #[must_use]
    pub fn div32(ctx: &Ctx, a: u32, b: u32) -> u32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: as in fma32.
            let r = unsafe { crate::ffi::recomp_fpe_div32(core::ptr::from_ref(ctx).cast_mut(), a.into(), b.into()) };
            r as u32
        }
        #[cfg(feature = "fake")]
        {
            let _ = ctx;
            (f32::from_bits(a) / f32::from_bits(b)).to_bits()
        }
    }
}

/// The game's log (`longshot_log.txt`).
pub mod log {
    /// A line's level, as the host's `HOS_LOG_*`.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
    pub enum Level {
        /// Something failed.
        Error = 0,
        /// Something is not right but the game goes on.
        Warn = 1,
        /// What happened.
        Info = 2,
        /// Detail for a developer.
        Debug = 3,
        /// Every call (`HOS_TRACE=1`).
        Trace = 4,
    }

    /// One line of the log. The host redacts it (user names, paths) before it is written.
    pub fn line(level: Level, text: &str) {
        #[cfg(not(feature = "fake"))]
        {
            let text = crate::c_string(text);
            // SAFETY: a printf-style call with the format "%s" and one NUL-terminated string argument.
            unsafe {
                crate::ffi::hos_log_at(level as i32, c"%s".as_ptr(), text.as_ptr());
            }
        }
        #[cfg(feature = "fake")]
        crate::fake::log(level, text);
    }

    /// A line at the error level.
    pub fn error(text: &str) {
        line(Level::Error, text);
    }
    /// A line at the warning level.
    pub fn warn(text: &str) {
        line(Level::Warn, text);
    }
    /// A line at the info level.
    pub fn info(text: &str) {
        line(Level::Info, text);
    }
    /// A line at the debug level.
    pub fn debug(text: &str) {
        line(Level::Debug, text);
    }
}

/// Clocks and counters.
pub mod time {
    /// The host's monotonic clock, in nanoseconds.
    #[must_use]
    pub fn now_ns() -> i64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a clock.
            unsafe { crate::ffi::hos_now_ns() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::now_ns()
        }
    }

    /// The calling thread's CPU time, in nanoseconds: what the mods' time budgets count.
    #[must_use]
    pub fn thread_cpu_ns() -> i64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a clock.
            unsafe { crate::ffi::game_host_thread_cpu_ns() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::cpu_ns()
        }
    }

    /// The calling thread's major page faults so far (swapping), `None` where they are not counted.
    #[must_use]
    pub fn major_faults() -> Option<i64> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a counter.
            let n = unsafe { crate::ffi::game_host_major_faults() };
            (n >= 0).then_some(n)
        }
        #[cfg(feature = "fake")]
        {
            None
        }
    }

    /// The game's presents so far: the frame number the log's lines name.
    #[must_use]
    pub fn present_count() -> i64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a counter.
            unsafe { crate::ffi::game_host_present_count() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::present_count()
        }
    }
}

/// What this build is.
pub mod info {
    /// `"<release> (source <fingerprint>)"`.
    #[must_use]
    pub fn version() -> String {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host's static string.
            crate::host_str(unsafe { crate::ffi::hos_version() }).unwrap_or_default()
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::version()
        }
    }

    /// Where the game's main module is in guest memory.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    pub struct MainImage {
        /// Its guest address; 0 when the build has no main.
        pub base: u64,
        /// Its size in bytes.
        pub size: u64,
        /// The end of its code (compiled by the lift, never read from guest memory); its read-only data starts there.
        pub code_end: u64,
    }

    /// The game's main module.
    #[must_use]
    pub fn main_image() -> MainImage {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: constants of the generated image.c, never written.
            unsafe {
                MainImage {
                    base: crate::ffi::hos_main_base,
                    size: crate::ffi::hos_main_size,
                    code_end: crate::ffi::hos_main_code_end,
                }
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::main_image()
        }
    }

    /// The game's main build id, in hex.
    #[must_use]
    pub fn build_id() -> String {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host's static string.
            crate::host_str(unsafe { crate::ffi::game_host_build_id() }).unwrap_or_default()
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::build_id()
        }
    }
}

/// The named locations of this game build (the lift's table of them).
pub mod locations {
    /// Every name the build's table has, with its guest address; empty for a build without the table.
    #[must_use]
    pub fn resolved() -> Vec<(String, u64)> {
        #[cfg(not(feature = "fake"))]
        {
            let mut at: *const u64 = core::ptr::null();
            // SAFETY: the host returns null or a null-terminated array of NUL-terminated names, and sets at to an
            // array of as many addresses; both live for the whole run.
            let names = unsafe { crate::ffi::hos_locations_resolved(&raw mut at) };
            let mut out = Vec::new();
            if names.is_null() || at.is_null() {
                return out;
            }
            for k in 0.. {
                // SAFETY: every index up to the null terminator is in the array; k stops at it.
                let name = unsafe { *names.add(k) };
                if name.is_null() {
                    break;
                }
                // SAFETY: a name of the host's (NUL-terminated), and its address at the same index of at.
                let addr = unsafe { *at.add(k) };
                out.push((crate::host_str(name).unwrap_or_default(), addr));
            }
            out
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::locations()
        }
    }
}

/// The host's own features that sit on the game's sites: the game side's callbacks read the site's registers and hand
/// them over.
pub mod features {
    /// The native mouse look, given the player camera before its update.
    pub fn mouse_camera(cam: u64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host reads the camera through its own checked guest reads.
        unsafe {
            crate::ffi::hos_mouse_camera(cam);
        }
        #[cfg(feature = "fake")]
        let _ = cam;
    }

    /// The button prompts, given a text box before the game draws it.
    pub fn prompts_text_draw(text_box: u64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call, as in mouse_camera.
        unsafe {
            crate::ffi::hos_prompts_text_draw(text_box);
        }
        #[cfg(feature = "fake")]
        let _ = text_box;
    }

    /// The button prompts, given a text box before its layout reads its status.
    pub fn prompts_text_layout(text_box: u64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call, as in mouse_camera.
        unsafe {
            crate::ffi::hos_prompts_text_layout(text_box);
        }
        #[cfg(feature = "fake")]
        let _ = text_box;
    }

    /// The button prompts, given FreeType's glyph slot before it is rendered.
    pub fn prompts_glyph(slot: u64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call, as in mouse_camera.
        unsafe {
            crate::ffi::hos_prompts_glyph(slot);
        }
        #[cfg(feature = "fake")]
        let _ = slot;
    }

    /// The temporal upscalers' camera jitter for the projection at guest address `projection` this frame, in clip
    /// space; `None` when none is added.
    #[must_use]
    pub fn jitter_clip(projection: u64) -> Option<[f32; 2]> {
        #[cfg(not(feature = "fake"))]
        {
            let mut out = [0f32; 2];
            // SAFETY: out holds the two floats the host writes.
            (unsafe { crate::ffi::hos_dlss_jitter_clip(projection, out.as_mut_ptr()) } != 0).then_some(out)
        }
        #[cfg(feature = "fake")]
        {
            let _ = projection;
            None
        }
    }
}

/// The host's C callbacks for the game's sites (the renderer's and the zstd decodes' features), as function pointers for
/// a site's `Handler::C`. Under the stand-in host each is a callback that does nothing (0), so tests link without the
/// host.
pub mod sites {
    use core::ffi::c_int;

    /// A C site callback of the host's.
    pub type CSiteFn = unsafe extern "C" fn(*mut crate::Ctx) -> c_int;

    /// The stand-in host's callback for every site: nothing done.
    #[cfg(feature = "fake")]
    unsafe extern "C" fn none(_: *mut crate::Ctx) -> c_int {
        0
    }

    macro_rules! site_fns {
        ($($(#[$m:meta])* $name:ident => $c:ident;)*) => {$(
            $(#[$m])*
            #[must_use]
            pub fn $name() -> CSiteFn {
                #[cfg(not(feature = "fake"))]
                {
                    crate::ffi::$c
                }
                #[cfg(feature = "fake")]
                {
                    none
                }
            }
        )*};
    }

    site_fns! {
        /// `zstd.stream`: the decode on the host's libzstd (host/hos_zstd.c).
        zstd_stream => hos_zstd_stream;
        /// `zstd.frames`: the whole-buffer decode (host/hos_zstd.c).
        zstd_frames => hos_zstd_frames;
        /// `render.sceneFormat`: the scene's format for Native HDR.
        scene_format => hos_site_scene_format;
        /// `dynres.fixedPath`: the fixed resolution path taken while the host holds it.
        dynres_fixed_path => hos_site_dynres_fixed_path;
        /// `dynres.dynamicFrame`: a dynamic path's frame counted.
        dynres_dynamic_frame => hos_site_dynres_dynamic_frame;
        /// `dynres.fixedScale`: the fixed path's scale.
        dynres_fixed_scale => hos_site_dynres_fixed_scale;
        /// `render.fixedScaleApply`: the recompute while the scale is not the chosen one.
        fixed_scale_apply => hos_site_fixed_scale_apply;
        /// `render.fixedScaleFlags`: the resolution object, the hardcoded scales' bits off.
        fixed_scale_flags => hos_site_fixed_scale_flags;
    }
}

/// The game's folders and switches.
pub mod paths {
    use std::path::PathBuf;

    /// One of the game's folders.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
    pub enum Dir {
        /// The RomFS folder the game is served from, when it is a folder (a developer's unpacked dump).
        Romfs,
        /// The saves' folder.
        User,
        /// The game folder.
        Game,
        /// The player's mods folder.
        Mods,
        /// The game folder's `cache/`.
        Cache,
        /// The installed system mods (`system_mods/`).
        SystemMods,
    }

    impl Dir {
        fn id(self) -> i32 {
            use crate::ffi::dir;
            match self {
                Dir::Romfs => dir::ROMFS,
                Dir::User => dir::USER,
                Dir::Game => dir::GAME,
                Dir::Mods => dir::MODS,
                Dir::Cache => dir::CACHE,
                Dir::SystemMods => dir::SYSTEM_MODS,
            }
        }
    }

    /// The folder, or `None` when this run has none.
    #[must_use]
    pub fn dir(which: Dir) -> Option<PathBuf> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host's string for the run.
            crate::host_str(unsafe { crate::ffi::game_host_dir(which.id()) }).map(PathBuf::from)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::dir(which.id())
        }
    }

    /// An environment switch's value (`gpu/vk/switches.def`), `None` when it is not set.
    #[must_use]
    pub fn switch(name: &str) -> Option<String> {
        #[cfg(not(feature = "fake"))]
        {
            let name = crate::c_string(name);
            // SAFETY: a NUL-terminated name; the host returns null or its own string.
            crate::host_str(unsafe { crate::ffi::game_host_switch(name.as_ptr()) })
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::switch(name)
        }
    }
}

/// The renderer's and the host's own options, still numbered (the game's settings are the game side's, by key).
pub mod options {
    /// The option of that id (`rx_option`), `otherwise` when it is not set.
    #[must_use]
    pub fn renderer(id: i32, otherwise: i32) -> i32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the renderer's option table.
            unsafe { crate::ffi::rx_option(id, otherwise) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::renderer_option(id).unwrap_or(otherwise)
        }
    }

    /// Asks for the options file to be written again: a setting kept in it changed without the menu.
    pub fn changed() {
        #[cfg(not(feature = "fake"))]
        // SAFETY: sets a flag of the renderer's.
        unsafe {
            crate::ffi::game_host_options_changed();
        }
        #[cfg(feature = "fake")]
        crate::fake::options_changed();
    }
}

/// The controller, the keyboard and the mouse, as the game sees them.
pub mod input {
    pub use crate::ffi::GameHostPad as Pad;

    /// What [`pad_read`] found.
    #[derive(Debug, Clone, Copy, PartialEq)]
    pub enum PadRead {
        /// The controller as the game last read it.
        Read(Pad),
        /// Not read since watching began.
        NotYet,
        /// The copy was torn by the game's reads: keep the last one.
        Torn,
    }

    /// Presses for the game, as the input movie writes them (`"0:A/200"`: pad 0's A held 200 ms).
    pub fn tap(presses: &str) {
        #[cfg(not(feature = "fake"))]
        {
            let p = crate::c_string(presses);
            // SAFETY: a NUL-terminated string the host parses and copies.
            unsafe { crate::ffi::hos_hid_tap(p.as_ptr()) }
        }
        #[cfg(feature = "fake")]
        crate::fake::tap(presses);
    }

    /// Starts or stops recording what the player holds each time the game reads the controller.
    pub fn pad_watch(on: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: sets the host's flag.
        unsafe {
            crate::ffi::game_host_pad_watch(i32::from(on));
        }
        #[cfg(feature = "fake")]
        let _ = on;
    }

    /// The player's controller as the game last read it, before any mod.
    #[must_use]
    pub fn pad_read() -> PadRead {
        #[cfg(not(feature = "fake"))]
        {
            let mut pad = Pad::default();
            // SAFETY: out points at a Pad of ours.
            match unsafe { crate::ffi::game_host_pad_read(&raw mut pad) } {
                1 => PadRead::Read(pad),
                0 => PadRead::NotYet,
                _ => PadRead::Torn,
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::pad().map_or(PadRead::NotYet, PadRead::Read)
        }
    }

    /// What the game reads until the next call: `pad` in place of the player's when given, and the buttons in
    /// `consume` taken away either way. `None` and 0 give the game its own read back.
    pub fn pad_publish(pad: Option<&Pad>, consume: u32) {
        #[cfg(not(feature = "fake"))]
        {
            let p = pad.map_or(core::ptr::null(), core::ptr::from_ref);
            // SAFETY: p is null or points at a Pad that outlives the call; the host copies it.
            unsafe { crate::ffi::game_host_pad_publish(i32::from(pad.is_some()), p, consume) }
        }
        #[cfg(feature = "fake")]
        crate::fake::pad_publish(pad.copied(), consume);
    }

    /// A button held for the game until `until_ns` (the host's clock): added to what it had, or set to exactly
    /// that when `exact` (0: let go).
    pub fn pad_press(button: u32, until_ns: i64, exact: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::game_host_pad_press(button as i32, until_ns, i32::from(exact));
        }
        #[cfg(feature = "fake")]
        let _ = (button, until_ns, exact);
    }

    /// Whether a key, by a keybind's name, is down for the game's window now; `None` for a name the host does not
    /// know. Every key reads up while the Insert menu has the keyboard.
    #[must_use]
    pub fn key_down(name: &str) -> Option<bool> {
        #[cfg(not(feature = "fake"))]
        {
            let n = crate::c_string(name);
            // SAFETY: a NUL-terminated name.
            match unsafe { crate::ffi::game_host_key_down(n.as_ptr()) } {
                1 => Some(true),
                0 => Some(false),
                _ => None,
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::key_down(name)
        }
    }

    /// Whether the player's input is not the game's now (the Insert menu or a mod's window has it, or the window
    /// is not in front).
    #[must_use]
    pub fn input_taken() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's flags.
            unsafe { crate::ffi::game_host_input_taken() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::input_taken()
        }
    }

    /// A rumble on the player's controller, strength 0 to 1, for `ms` (0 ends one).
    pub fn rumble(strength: f64, ms: i32) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::game_host_rumble(strength, ms);
        }
        #[cfg(feature = "fake")]
        let _ = (strength, ms);
    }

    /// The mouse's movement since the last call, when it is captured.
    #[must_use]
    pub fn pointer_take() -> Option<(f64, f64)> {
        #[cfg(not(feature = "fake"))]
        {
            let (mut dx, mut dy) = (0.0, 0.0);
            // SAFETY: both point at locals.
            let captured = unsafe { crate::ffi::game_host_pointer_take(&raw mut dx, &raw mut dy) };
            (captured != 0).then_some((dx, dy))
        }
        #[cfg(feature = "fake")]
        {
            None
        }
    }

    /// A mod's pointer capture holds the mouse (`true`), or gives it back to the game's mouse look.
    pub fn pointer_hold(on: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::game_host_pointer_hold(i32::from(on));
        }
        #[cfg(feature = "fake")]
        let _ = on;
    }
}

/// The game's own files as the host indexes them (the dump's RomFS, before any mod's layer).
pub mod romfs {
    /// One entry of a folder.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub struct Entry {
        /// Its name in the folder.
        pub name: String,
        /// Whether it is a folder.
        pub is_dir: bool,
        /// A file's size in bytes.
        pub size: u64,
    }

    /// Whether the host's index is read.
    #[must_use]
    pub fn ready() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a flag.
            unsafe { crate::ffi::hos_romfs_ready() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            true
        }
    }

    /// A file's size, `None` when there is none.
    #[must_use]
    pub fn stat(rel: &str) -> Option<u64> {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            let mut size = 0u64;
            // SAFETY: a NUL-terminated path and a local.
            // (1 a file; 2 a folder, which has no size)
            (unsafe { crate::ffi::hos_romfs_stat(r.as_ptr(), &raw mut size) } == 1).then_some(size)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).map(|b| b.len() as u64)
        }
    }

    /// A file read whole, `None` when there is none or it is larger than `limit`.
    #[must_use]
    pub fn read(rel: &str, limit: usize) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            let mut n = 0usize;
            // SAFETY: a NUL-terminated path and a local; the host returns null or a malloc'd buffer of n bytes.
            let p = unsafe { crate::ffi::hos_romfs_read(r.as_ptr(), &raw mut n, limit) };
            if p.is_null() {
                return None;
            }
            // SAFETY: p holds n bytes the host allocated for us; copied, then freed with the host's free.
            let out = unsafe { core::slice::from_raw_parts(p, n) }.to_vec();
            // SAFETY: p came from the host's allocator and is not used again.
            unsafe { crate::ffi::game_host_free(p.cast()) };
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).filter(|b| b.len() <= limit)
        }
    }

    /// The first `n` bytes of a file (fewer when it is shorter), `None` when there is none. A file the .nup keeps as a
    /// zstd frame gives its decoded bytes from the frame's first blocks.
    #[must_use]
    pub fn head(rel: &str, n: usize) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            let mut out = vec![0u8; n];
            // SAFETY: a NUL-terminated path and a buffer of n bytes; size may be null.
            let got = unsafe { crate::ffi::hos_romfs_head(r.as_ptr(), out.as_mut_ptr().cast(), n, core::ptr::null_mut()) };
            let got = usize::try_from(got).ok()?;
            out.truncate(got.min(n));
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).map(|b| b[..b.len().min(n)].to_vec())
        }
    }

    /// A `.zs` file read and decoded whole (with the game's zstd dictionaries), `None` when there is none, it is not
    /// zstd, or it decodes to more than `limit` bytes. The stand-in host's RomFS files are taken as decoded already.
    #[must_use]
    pub fn read_zs(rel: &str, limit: usize) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            let mut n = 0usize;
            // SAFETY: a NUL-terminated path and a local; the host returns null or a malloc'd buffer of n bytes.
            let p = unsafe { crate::ffi::hos_zs_read_romfs(r.as_ptr(), &raw mut n, limit) };
            if p.is_null() {
                return None;
            }
            // SAFETY: p holds n bytes the host allocated for us; copied, then freed with the host's free.
            let out = unsafe { core::slice::from_raw_parts(p, n) }.to_vec();
            // SAFETY: p came from the host's allocator and is not used again.
            unsafe { crate::ffi::game_host_free(p.cast()) };
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).filter(|b| b.len() <= limit)
        }
    }

    /// The entries of a folder, `None` when there is no such folder.
    #[must_use]
    pub fn list(rel: &str) -> Option<Vec<Entry>> {
        #[cfg(not(feature = "fake"))]
        {
            unsafe extern "C" fn visit(
                arg: *mut core::ffi::c_void,
                name: *const core::ffi::c_char,
                is_dir: i32,
                size: u64,
            ) {
                // SAFETY: arg is the Vec list() passed, alive for the call; name is the host's NUL-terminated
                // string for this call.
                let (out, name) = unsafe { (&mut *arg.cast::<Vec<Entry>>(), core::ffi::CStr::from_ptr(name)) };
                out.push(Entry { name: name.to_string_lossy().into_owned(), is_dir: is_dir != 0, size });
            }
            let r = crate::c_string(rel);
            let mut out: Vec<Entry> = Vec::new();
            // SAFETY: visit only runs during the call, with our Vec.
            // (the count of entries, -1 for no folder: an empty folder is one)
            let found = unsafe { crate::ffi::hos_romfs_list(r.as_ptr(), visit, (&raw mut out).cast()) };
            (found >= 0).then_some(out)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_list(rel)
        }
    }
}

/// The game folder's own files.
pub mod files {
    use std::path::Path;

    /// The part of a host path under the RomFS folder the game is served from (to read with [`crate::romfs`]),
    /// `None` when it is not in it.
    #[must_use]
    pub fn romfs_rel(path: &str) -> Option<String> {
        #[cfg(not(feature = "fake"))]
        {
            let p = crate::c_string(path);
            // SAFETY: a NUL-terminated path; the host returns null or a pointer into it, copied before p is dropped.
            crate::host_str(unsafe { crate::ffi::hos_fs_romfs_rel(p.as_ptr()) })
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_rel(path)
        }
    }

    /// The host path the game's path (`content:/Tex/...`) is read from, with the mods', the overlay's and the mounted
    /// game files' precedence; `None` for a mount the host does not know.
    #[must_use]
    pub fn resolve_read(guest: &str) -> Option<String> {
        #[cfg(not(feature = "fake"))]
        {
            let g = crate::c_string(guest);
            // (nn_fs.c's HOS_FS_PATH)
            let mut out = [0 as core::ffi::c_char; 1024];
            // SAFETY: a NUL-terminated path and a buffer of out.len() bytes.
            if unsafe { crate::ffi::hos_fs_resolve_read(g.as_ptr(), out.as_mut_ptr(), out.len()) } == 0 {
                return None;
            }
            // SAFETY: the host wrote a NUL-terminated path into out (zeroed, so it ends anyway).
            Some(unsafe { core::ffi::CStr::from_ptr(out.as_ptr()) }.to_string_lossy().into_owned())
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::resolve_read(guest)
        }
    }

    /// The file written whole and moved over the old one, so a crash never leaves half of it: `true` when written.
    #[must_use]
    pub fn atomic_write(path: &Path, data: &[u8]) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            let p = crate::c_string(&path.to_string_lossy());
            // SAFETY: a NUL-terminated path and a slice that outlives the call.
            unsafe { crate::ffi::game_host_atomic_write(p.as_ptr(), data.as_ptr().cast(), data.len()) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::write_file(path, data);
            true
        }
    }
}

/// The network engine: mods' WebSockets and HTTPS, and the system mods' local IPC.
pub mod net {
    /// What a connection is.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum Kind {
        /// A WebSocket.
        WebSocket = 1,
        /// One HTTPS request.
        Https = 2,
    }

    /// One event of a connection.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum Event {
        /// The connection opened.
        Opened {
            /// Its handle.
            link: u64,
        },
        /// A message arrived.
        Message {
            /// Its handle.
            link: u64,
            /// The bytes.
            data: Vec<u8>,
            /// Whether it is text.
            text: bool,
        },
        /// The connection closed.
        Closed {
            /// Its handle.
            link: u64,
            /// The close code.
            code: i32,
        },
        /// The connection failed.
        Failed {
            /// Its handle.
            link: u64,
        },
        /// An HTTPS answer.
        Answer {
            /// Its handle.
            link: u64,
            /// The HTTP status.
            status: i32,
            /// The body.
            body: Vec<u8>,
        },
    }

    /// Whether the network engine runs.
    #[must_use]
    pub fn available() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a flag.
            unsafe { crate::ffi::game_host_net_available() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            false
        }
    }

    /// Opens a connection for `owner` (a mod's id): its handle, or why it was refused.
    pub fn open(owner: &str, kind: Kind, url: &str, headers_json: &str, body: &[u8]) -> Result<u64, String> {
        #[cfg(not(feature = "fake"))]
        {
            let (o, u, h) = (crate::c_string(owner), crate::c_string(url), crate::c_string(headers_json));
            let mut why = [0 as core::ffi::c_char; 256];
            // SAFETY: NUL-terminated strings, a slice and a buffer of why.len() bytes, all outliving the call.
            let link = unsafe {
                crate::ffi::game_host_net_open(
                    o.as_ptr(),
                    kind as i32,
                    u.as_ptr(),
                    h.as_ptr(),
                    body.as_ptr(),
                    body.len(),
                    why.as_mut_ptr(),
                    why.len(),
                )
            };
            if link != 0 {
                return Ok(link);
            }
            // SAFETY: the host wrote a NUL-terminated message into why (zeroed, so it ends anyway).
            Err(unsafe { core::ffi::CStr::from_ptr(why.as_ptr()) }.to_string_lossy().into_owned())
        }
        #[cfg(feature = "fake")]
        {
            let _ = (owner, kind, url, headers_json, body);
            Err("the network engine is not running".to_owned())
        }
    }

    /// Opens a local endpoint the system mods declare: its handle, or why not.
    pub fn ipc_open(owner: &str, endpoint: &str) -> Result<u64, String> {
        #[cfg(not(feature = "fake"))]
        {
            let (o, e) = (crate::c_string(owner), crate::c_string(endpoint));
            let mut why = [0 as core::ffi::c_char; 256];
            // SAFETY: NUL-terminated strings and a buffer of why.len() bytes.
            let link = unsafe { crate::ffi::game_host_ipc_open(o.as_ptr(), e.as_ptr(), why.as_mut_ptr(), why.len()) };
            if link != 0 {
                return Ok(link);
            }
            // SAFETY: as in open.
            Err(unsafe { core::ffi::CStr::from_ptr(why.as_ptr()) }.to_string_lossy().into_owned())
        }
        #[cfg(feature = "fake")]
        {
            let _ = (owner, endpoint);
            Err("the network engine is not running".to_owned())
        }
    }

    /// Sends on a connection: `false` when it is gone or its queue is full.
    #[must_use]
    pub fn send(link: u64, data: &[u8], text: bool) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a slice that outlives the call; the engine copies it.
            unsafe { crate::ffi::game_host_net_send(link, data.as_ptr(), data.len(), i32::from(text)) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            let _ = (link, data, text);
            false
        }
    }

    /// Closes a connection; its close event still comes.
    pub fn close(link: u64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::game_host_net_close(link);
        }
        #[cfg(feature = "fake")]
        let _ = link;
    }

    /// The next event of any connection.
    #[must_use]
    pub fn poll() -> Option<Event> {
        #[cfg(not(feature = "fake"))]
        {
            let mut ev = crate::ffi::GameHostNetEvent {
                link: 0,
                kind: 0,
                status: 0,
                data: core::ptr::null(),
                len: 0,
                text: 0,
            };
            // SAFETY: ev is ours; the engine fills it.
            if unsafe { crate::ffi::game_host_net_poll(&raw mut ev) } == 0 {
                return None;
            }
            let data = if ev.data.is_null() {
                Vec::new()
            } else {
                // SAFETY: the engine's buffer of ev.len bytes, valid until the event is freed below.
                unsafe { core::slice::from_raw_parts(ev.data, ev.len) }.to_vec()
            };
            let link = ev.link;
            let out = match ev.kind {
                1 => Event::Opened { link },
                2 => Event::Message { link, data, text: ev.text != 0 },
                3 => Event::Closed { link, code: ev.status },
                5 => Event::Answer { link, status: ev.status, body: data },
                _ => Event::Failed { link },
            };
            // SAFETY: the event the engine filled, freed once.
            unsafe { crate::ffi::game_host_net_event_free(&raw mut ev) };
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            None
        }
    }
}

// (kept for the stand-in host's own messages; the real host's strings are read with host_str)
#[cfg(feature = "fake")]
#[allow(dead_code)]
fn host_str(p: *const c_char) -> Option<String> {
    if p.is_null() {
        return None;
    }
    // SAFETY: as the real one's.
    Some(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned())
}

/// The button prompts' files, which the host builds.
pub mod prompts {
    use std::path::{Path, PathBuf};

    /// The prompts' file for a RomFS path by its key (lower case, '/'), `None` when they replace none. `mod_file`: a
    /// mod's file for the path: the prompts give way to it, but for the size table, which gets their entries merged in.
    #[must_use]
    pub fn romfs(key: &str, mod_file: Option<&Path>) -> Option<PathBuf> {
        #[cfg(not(feature = "fake"))]
        {
            let k = crate::c_string(key);
            let m = mod_file.map(|p| crate::c_string(&p.to_string_lossy()));
            let mut out = [0 as core::ffi::c_char; 1024];
            // SAFETY: NUL-terminated strings (or null) and a buffer of out.len() bytes, all outliving the call.
            let found = unsafe {
                crate::ffi::hos_prompts_romfs(
                    k.as_ptr(),
                    m.as_ref().map_or(core::ptr::null(), |m| m.as_ptr()),
                    out.as_mut_ptr(),
                    out.len(),
                )
            };
            if found == 0 {
                return None;
            }
            // SAFETY: the host wrote a NUL-terminated path into out (zeroed, so it ends anyway).
            Some(PathBuf::from(unsafe { core::ffi::CStr::from_ptr(out.as_ptr()) }.to_string_lossy().into_owned()))
        }
        #[cfg(feature = "fake")]
        {
            let _ = (key, mod_file);
            None
        }
    }
}

/// Images the game side makes: BC7 encoding by the host's bc7enc.
pub mod image {
    /// One 4x4 block of RGBA8 pixels (rows top first) as a BC7 block, encoded by bc7enc with the settings the C texture
    /// writer used: perceptual weights for an sRGB texture, linear for data.
    #[must_use]
    pub fn bc7_block(rgba: &[u8; 64], srgb: bool) -> [u8; 16] {
        #[cfg(not(feature = "fake"))]
        {
            let mut out = [0u8; 16];
            // SAFETY: rgba is 64 readable bytes and out 16 writable ones, both outliving the call.
            unsafe { crate::ffi::game_host_bc7_block(rgba.as_ptr(), i32::from(srgb), out.as_mut_ptr()) };
            out
        }
        #[cfg(feature = "fake")]
        {
            // (a stand-in, not BC7, for layout tests only)
            let mut out = [0u8; 16];
            out[0] = 0x40 | u8::from(srgb);
            out[1..].copy_from_slice(&rgba[..15]);
            out
        }
    }
}
