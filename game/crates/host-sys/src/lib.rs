//! The host's side of the game boundary, as Rust: what `host/game_host.h` gives the game (game/DESIGN.md).
//!
//! The game side calls the host only through this crate. [`ffi`] has the C declarations; the modules below wrap
//! each in a function that is safe to call, so the rest of the game side holds no `extern` block and no `unsafe` for
//! the host. Guest memory itself is the `guest` crate's: this one hands it only addresses and host pointers.
//!
//! With the feature `fake`, the same functions talk to [`fake`], an in-process stand-in host (guest memory in
//! buffers, a log kept in memory, a clock the test sets), for game-free tests. The game never builds with it.
//!
//! [`ffi`] binds `host/game_host.h` by its own names: every declaration is a function or global the host defines.
//! Every wrapper below is over a function the header declares.
#![allow(unsafe_code)]

/// Whether this build has the stand-in host (the feature `fake`): every call answered in memory, no host's C reached.
/// Cargo turns a feature on for every crate of one invocation, so a check of the whole workspace (`cargo clippy
/// --workspace`, `cargo test --workspace`) builds the game's crates with it, through `modtool`. A binary that links the
/// game must never have it on: `longshot-game`'s `game_init` refuses to start with it. Build the game (`cargo build -p
/// longshot-rs`) and the builder in separate cargo invocations, never together.
pub const FAKE: bool = cfg!(feature = "fake");

pub mod bindings;
pub mod ctx;
#[cfg(feature = "fake")]
pub mod fake;
pub mod ffi;
pub mod movies;
pub mod output_preview;
pub mod settings_abi;
pub mod settings_link;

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
    /// The class of guest memory `[addr, addr + len)` is wholly in (`region::*`), 0 when it is not wholly mapped.
    #[must_use]
    pub fn region(addr: u64, len: u64) -> i32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call.
            unsafe { crate::ffi::hos_mem_region(addr, len) }
        }
        #[cfg(feature = "fake")]
        {
            if crate::fake::range(addr, len).is_some() { region::HEAP } else { 0 }
        }
    }

    /// [`region`]'s classes.
    pub mod region {
        /// The game's image.
        pub const IMAGE: i32 = 1;
        /// Longshot's own objects.
        pub const SYSTEM: i32 = 2;
        /// The heap.
        pub const HEAP: i32 = 3;
        /// An address region the game mapped.
        pub const REGION: i32 = 4;
    }

    use core::ptr::NonNull;

    /// A host pointer to the `len` guest bytes at `addr`, or `None` when any of them is outside the guest window
    /// (or the range wraps). The pointer is valid for the whole run: the window is mapped once and never moves.
    #[must_use]
    pub fn range(addr: u64, len: u64) -> Option<NonNull<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host checks the range and returns null or a pointer into its mapped window.
            NonNull::new(unsafe { crate::ffi::hos_guest_bytes(addr, len) }.cast::<u8>())
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::range(addr, len)
        }
    }

    /// The guest bytes at `addr` copied into `out` without ever faulting: `false` when any of them is outside the guest
    /// window or, on Windows, on a page with no memory behind it now (the heap is committed as the game touches it, and
    /// pages it gives back are decommitted: a plain read would fault and commit the page). For reads of memory the game
    /// may have let go of (the mod API's `memory.read`); `out` is left as it was or part filled when `false`.
    #[must_use]
    pub fn copy_out(addr: u64, out: &mut [u8]) -> bool {
        if out.is_empty() {
            return true;
        }
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: out is writable for its length; the host checks the guest range and copies through the kernel
            // on Windows, so no page fault is taken.
            unsafe { crate::ffi::hos_mem_copy_out(addr, out.as_mut_ptr().cast(), out.len() as u64) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            let Some(p) = crate::fake::range(addr, out.len() as u64) else { return false };
            // SAFETY: the stand-in's range is one of this thread's buffers, out.len() bytes long from p.
            unsafe { core::ptr::copy_nonoverlapping(p.as_ptr(), out.as_mut_ptr(), out.len()) };
            true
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
            crate::ffi::hos_free(p);
        }
        #[cfg(feature = "fake")]
        let _ = p;
    }

    /// Marks the pages of a range the game side wrote, as the lifted code's stores do, so the renderer's write
    /// watch and the control bridge's watches see it.
    pub fn mark(addr: u64, len: u64) {
        #[cfg(not(feature = "fake"))]
        {
            // (the host's size is 32 bits: a longer range in parts, each page marked once)
            const PART: u64 = 1 << 30;
            let mut at = addr;
            let mut left = len;
            while left > 0 {
                let n = left.min(PART);
                // SAFETY: stores into the host's mark table, one a page, for any address.
                unsafe { crate::ffi::hos_guest_mark(at, n as core::ffi::c_uint) };
                at = at.wrapping_add(n);
                left -= n;
            }
        }
        #[cfg(feature = "fake")]
        crate::fake::mark(addr, len);
    }

    /// Sleeps while the aligned 32-bit guest word at `addr` holds `expected`, at most `ms` milliseconds (`None`: no
    /// limit): `true` when woken or the word changed, `false` when the time ran out (or the system has no such wait, or
    /// `addr` is no aligned word of the window). A wake may be spurious: read the word again.
    pub fn wait32(addr: u64, expected: u32, ms: Option<u32>) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host checks the address and only reads the word.
            unsafe { crate::ffi::hos_guest_wait32(addr, expected, ms.unwrap_or(u32::MAX)) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::wait32(addr, expected, ms)
        }
    }

    /// Wakes one thread sleeping in [`wait32`] on the guest word at `addr`, or every one (`all`).
    pub fn wake32(addr: u64, all: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host checks the address and does not write the word.
        unsafe {
            crate::ffi::hos_guest_wake32(addr, i32::from(all));
        }
        #[cfg(feature = "fake")]
        crate::fake::wake32(addr, all);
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
    /// `ctx` must be the calling guest thread's own context (as the lifted code handed it to the hook making the call,
    /// or [`current_ctx`]'s), and not borrowed elsewhere for the call's length: the host writes it and puts every
    /// register back afterwards. A null `ctx`, or another thread's, is refused (`None`).
    pub unsafe fn game_call(ctx: *mut Ctx, fn_addr: u64, sp: u64, args: &[u64]) -> Option<u64> {
        if args.len() > 8 {
            return None;
        }
        #[cfg(not(feature = "fake"))]
        {
            let mut ret = 0u64;
            // SAFETY: the caller's contract for ctx; args points at args.len() values, and ret is ours.
            let ran =
                unsafe { crate::ffi::game_call(ctx, fn_addr, sp, args.len() as i32, args.as_ptr(), &raw mut ret) };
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
                crate::ffi::game_call_more(
                    ctx,
                    fn_addr,
                    sp,
                    args.len() as i32,
                    args.as_ptr(),
                    &raw mut ret,
                    &raw const more,
                )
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

    /// The calling guest thread's own context (`hos_ctx`: the thread's, or the fiber's it runs), null on a thread that
    /// is no guest thread.
    #[must_use]
    pub fn current_ctx() -> *mut Ctx {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's thread-local pointer.
            unsafe { crate::ffi::hos_ctx() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::own_ctx()
        }
    }

    /// The function the thread's last replace-site hook stored (`hos_site_callee`).
    #[must_use]
    pub fn site_callee() -> u64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's thread-local.
            unsafe { crate::ffi::hos_site_callee_get() }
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
            crate::ffi::hos_site_callee_set(callee);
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

mod os_clock {
    //! The OS's thread CPU clock, apart from the host's (`time::os_thread_cpu_ns`).

    #[cfg(unix)]
    pub(crate) fn thread_cpu_ns() -> i64 {
        #[repr(C)]
        struct Timespec {
            sec: i64,
            nsec: i64,
        }
        unsafe extern "C" {
            fn clock_gettime(clock: i32, out: *mut Timespec) -> i32;
        }
        // (CLOCK_THREAD_CPUTIME_ID: 3 on Linux, 16 on macOS)
        const THREAD: i32 = if cfg!(target_os = "macos") { 16 } else { 3 };
        let mut t = Timespec { sec: 0, nsec: 0 };
        // SAFETY: t is a timespec the call writes (64-bit fields on the 64-bit targets the game's tools build for).
        if unsafe { clock_gettime(THREAD, &raw mut t) } != 0 {
            return super::os_clock::wall_ns();
        }
        t.sec.saturating_mul(1_000_000_000).saturating_add(t.nsec)
    }

    // (Windows: the wall's. Its thread times (GetThreadTimes) move in 15.6 ms ticks, of no use for a callback's
    // fraction of a ms; mod test's cost checks scale their ceilings by a reference timed on the same clock)
    #[cfg(not(unix))]
    pub(crate) fn thread_cpu_ns() -> i64 {
        wall_ns()
    }

    #[allow(dead_code, reason = "the fallback of a clock that failed, or of an OS with none")]
    pub(crate) fn wall_ns() -> i64 {
        use std::sync::OnceLock;
        static START: OnceLock<std::time::Instant> = OnceLock::new();
        i64::try_from(START.get_or_init(std::time::Instant::now).elapsed().as_nanos()).unwrap_or(i64::MAX)
    }
}

/// Clocks and counters.
pub mod time {
    /// The calling thread's CPU time on the OS's own clock, in nanoseconds, the fake host's too (whose clocks are the
    /// test's): what `mod test`'s cost checks read. Time the thread waited for a core is not in it, so a busy PC does
    /// not move it as it moves the wall clock. On Windows (whose thread times tick at 15.6 ms) and where the OS has no
    /// such clock, the wall's.
    #[must_use]
    pub fn os_thread_cpu_ns() -> i64 {
        crate::os_clock::thread_cpu_ns()
    }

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

    /// The calling thread's CPU time, in nanoseconds, user and kernel (the mods' budgets count the user part:
    /// [`thread_user_ns`]).
    #[must_use]
    pub fn thread_cpu_ns() -> i64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a clock.
            unsafe { crate::ffi::hos_thread_cpu_ns() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::cpu_ns()
        }
    }

    /// The calling thread's user-mode CPU time, in nanoseconds: what the mods' time budgets count. The kernel's time
    /// for the thread (its page faults, zram's decompression, the system calls) is [`thread_cpu_ns`] less this; on
    /// Windows the two are the thread's whole CPU time, the kernel's in it.
    #[must_use]
    pub fn thread_user_ns() -> i64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a clock.
            unsafe { crate::ffi::hos_thread_user_ns() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::user_ns()
        }
    }

    /// The calling thread's major page faults so far (swapping), `None` where they are not counted.
    #[must_use]
    pub fn major_faults() -> Option<i64> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads a counter.
            let n = unsafe { crate::ffi::hos_thread_major_faults() };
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
            // SAFETY: an atomic read of the host's counter (a volatile int64_t it writes).
            unsafe { crate::ffi::hos_present_count.load(core::sync::atomic::Ordering::Relaxed) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::present_count()
        }
    }
}

/// What this build is.
pub mod info {
    /// The game's language as the player chose it (`"en-US"`, `"fr"` ...); `"en-US"` when the host has none.
    #[must_use]
    pub fn game_language() -> String {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host's static string, or null.
            crate::host_str(unsafe { crate::ffi::hos_game_language() })
                .filter(|s| !s.is_empty())
                .unwrap_or_else(|| "en-US".to_owned())
        }
        #[cfg(feature = "fake")]
        {
            "en-US".to_owned()
        }
    }

    /// Every movie's totals this session (the performance summary's five numbers).
    #[must_use]
    pub fn movie_stats() -> [i64; 5] {
        #[cfg(not(feature = "fake"))]
        {
            let mut out = [0i64; 5];
            // SAFETY: out holds the five numbers the host writes.
            unsafe { crate::ffi::hos_movie_stats(out.as_mut_ptr()) };
            out
        }
        #[cfg(feature = "fake")]
        {
            [0; 5]
        }
    }

    /// The widescreen picture's size as `(w, h)`, `(0, 0)` for none (16:9): the host's `hos_wide_out`, set at the start.
    #[must_use]
    pub fn wide_out() -> (u32, u32) {
        #[cfg(not(feature = "fake"))]
        let v = {
            // SAFETY: a host global read atomically.
            unsafe { crate::ffi::hos_wide_out.load(core::sync::atomic::Ordering::Relaxed) }
        };
        #[cfg(feature = "fake")]
        let v = 0u64;
        #[allow(clippy::cast_possible_truncation, reason = "the two words of h << 32 | w")]
        ((v & 0xffff_ffff) as u32, (v >> 32) as u32)
    }

    /// The sun's shadow size past 3072 the render targets' pool has room for (host/nn_applet.c, host/shadow_res.h),
    /// 0 for none.
    #[must_use]
    pub fn shadow_res_granted() -> u32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a host global read atomically.
            unsafe { crate::ffi::hos_shadow_res_granted.load(core::sync::atomic::Ordering::Relaxed) }
        }
        #[cfg(feature = "fake")]
        {
            0
        }
    }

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

    /// The stamp of the builder that built the game (host/version.c's `hos_build_stamp`): its channel's `hello` says it,
    /// and the builder that starts the game refuses another's. Empty with none (and in the fake host).
    #[must_use]
    pub fn build_stamp() -> String {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host's static string.
            crate::host_str(unsafe { crate::ffi::hos_build_stamp() }).unwrap_or_default()
        }
        #[cfg(feature = "fake")]
        {
            String::new()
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
            // (the generated image's NUL-terminated array of hex digits, never written; its first character's address is
            // the array's: a raw pointer to a static is made safely)
            crate::host_str(&raw const crate::ffi::hos_main_build_id).unwrap_or_default()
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
    /// The Output resolution's size, `(width, height)`: 2560 x 1440 as the game ships (`hos_output_size`). Under the
    /// stand-in host, the shipped size.
    #[must_use]
    pub fn output_size() -> (u32, u32) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: value calls; the host reads its own settings.
        unsafe {
            (crate::ffi::hos_output_size(0), crate::ffi::hos_output_size(1))
        }
        #[cfg(feature = "fake")]
        {
            (2560, 1440)
        }
    }

    /// The render targets' GPU pool for this output, from the game's `game` bytes (`hos_rt_pool_size`: the host's
    /// policy, scaled with the output's pixels, at least 512 MB, with the sun shadows' room). Under the stand-in host,
    /// `game`.
    #[must_use]
    pub fn rt_pool_size(game: u64) -> u64 {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::hos_rt_pool_size(game)
        }
        #[cfg(feature = "fake")]
        {
            game
        }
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

/// The host's C callbacks for the game's sites (the zstd decodes'), as function pointers for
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
        /// `present.eventPoll` and `present.eventPollLoop`: the game's present poll answered at once with the render thread,
        /// else the call made (host/nvn_native.c).
        present_event_poll => hos_site_present_event_poll;
        /// `present.pollSleep`: the next sleep counted as the present poll's (host/hos_thread.c).
        present_poll_sleep => hos_site_present_poll_sleep;
        /// `present.queueWait`: the presentation thread's idle wait watched (host/nvn_native.c).
        present_queue_wait => hos_site_present_queue_wait;
        /// `present.preAcquire`: the preview window published or swapped back (host/nvn_native.c).
        present_pre_acquire => hos_site_present_pre_acquire;
        /// `present.windowMade`: the call made, the window's owner recorded (host/nvn_native.c).
        present_window_made => hos_site_present_window_made;
        /// `output.nativeRebuild`: the native output's rebuild deferred while a detached output is published
        /// (host/nvn_native.c, which keeps that state).
        defer_native_output_rebuild => hos_defer_native_output_rebuild;
    }
}

/// The renderer's state on the rendering sites (`host/nn_vi.c` sets it from the Insert menu's rows at each present): what
/// the core's callbacks there read (`game_core::render`), and what they hand back to the host.
pub mod render {
    #[cfg(not(feature = "fake"))]
    use core::sync::atomic::Ordering::Relaxed;

    /// The scene buffer is to be RGBA16F (`hos_scene_rgba16f`): a mod asked for it and HDR is Native.
    #[must_use]
    pub fn scene_rgba16f() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic read of the host's switch (a volatile int it writes).
            unsafe { crate::ffi::hos_scene_rgba16f.load(Relaxed) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::render().scene_rgba16f
        }
    }

    /// A mod asks for the RGBA16F scene, or no more (`hos_scene_rgba16f_wanted`): the host takes it with Native HDR
    /// alone, at its next present (`scene_rgba16f`).
    pub fn want_scene_rgba16f(on: bool) {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic store to the host's word (a volatile int only the game side writes).
            unsafe { crate::ffi::hos_scene_rgba16f_wanted.store(i32::from(on), Relaxed) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::with_render(|r| r.scene_rgba16f_wanted = on);
        }
    }

    /// Whether a mod asks for the RGBA16F scene (`hos_scene_rgba16f_wanted`).
    #[must_use]
    pub fn scene_rgba16f_wanted() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic read of the word.
            unsafe { crate::ffi::hos_scene_rgba16f_wanted.load(Relaxed) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::render().scene_rgba16f_wanted
        }
    }

    /// Whether the host holds the fixed resolution path (`hos_fixed_resolution`).
    #[must_use]
    pub fn fixed_resolution() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic read of the host's switch (a volatile int it writes).
            unsafe { crate::ffi::hos_fixed_resolution.load(Relaxed) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::render().fixed_resolution
        }
    }

    /// The fixed path's scale, a float's bits (`hos_fixed_scale_bits`; 1.0 as shipped).
    #[must_use]
    pub fn fixed_scale_bits() -> u32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic read of the host's value (a volatile uint32_t it writes).
            unsafe { crate::ffi::hos_fixed_scale_bits.load(Relaxed) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::render().fixed_scale_bits
        }
    }

    /// One more frame of the dynamic path (`hos_dynres_runs`, which host/nn_vi.c reads: it holds the fixed path once
    /// the dynamic one has filled the 3D's fields).
    pub fn count_dynamic_frame() {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic add to the host's counter (a volatile int only this site writes).
            unsafe {
                crate::ffi::hos_dynres_runs.fetch_add(1, Relaxed);
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::with_render(|r| r.dynamic_frames = r.dynamic_frames.wrapping_add(1));
        }
    }

    /// The 3D's resolution object, for the host's log of its fields (`hos_res_module`).
    pub fn publish_res_module(object: u64) {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic store to the host's word (a volatile uint64_t only this site writes).
            unsafe { crate::ffi::hos_res_module.store(object, Relaxed) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::with_render(|r| r.res_module = object);
        }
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
        /// The user folder (`--user`: the player's settings; the saves too, unless a launcher profile keeps them).
        User,
        /// The folder the saves are kept in (`save/<uid>/slot_NN/`, `save-work/`): a launcher profile's `saves/`,
        /// else the user folder.
        Saves,
        /// The game folder.
        Game,
        /// The profile's manual mods: `mods/` in the folder `LONGSHOT_PROFILE` names (none without a profile).
        Mods,
        /// The game folder's `cache/`.
        Cache,
        /// The installed system mods (`system_mods/` in the game folder).
        SystemMods,
    }

    /// The folder, or `None` when this run has none.
    #[must_use]
    pub fn dir(which: Dir) -> Option<PathBuf> {
        #[cfg(not(feature = "fake"))]
        {
            match which {
                // SAFETY: the host's strings, set once before any game thread and never freed.
                Dir::Romfs => crate::host_str(unsafe { crate::ffi::hos_romfs_dir }).map(PathBuf::from),
                // SAFETY: as for Romfs.
                Dir::User => crate::host_str(unsafe { crate::ffi::hos_user_dir }).map(PathBuf::from),
                // SAFETY: a value call; the host's string, chosen once before any game thread and never freed.
                Dir::Saves => crate::host_str(unsafe { crate::ffi::hos_saves_root() }).map(PathBuf::from),
                // SAFETY: the host's string for the run, worked out once.
                Dir::Game => crate::host_str(unsafe { crate::ffi::hos_game_folder() })
                    .filter(|g| !g.is_empty())
                    .map(PathBuf::from),
                Dir::Mods => {
                    switch("LONGSHOT_PROFILE").filter(|p| !p.is_empty()).map(|p| PathBuf::from(p).join("mods"))
                }
                Dir::Cache => dir(Dir::Game).map(|g| g.join("cache")),
                Dir::SystemMods => dir(Dir::Game).map(|g| g.join("system_mods")),
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::dir(which)
        }
    }

    /// A mod's save profile's folder keeps the run's saves from now on (`hos_saves_profile`): [`Dir::Saves`] is it.
    /// `game_init` only, before the guest's first instruction. The host ends the start when the folder cannot be used
    /// (never the player's own saves instead); a path that is not UTF-8 is refused the same way.
    pub fn saves_profile(folder: &std::path::Path) {
        #[cfg(not(feature = "fake"))]
        {
            let f = crate::c_string(folder.to_str().unwrap_or(""));
            // SAFETY: a NUL-terminated string the host copies; it returns only when the folder is the saves' now.
            unsafe { crate::ffi::hos_saves_profile(f.as_ptr()) }
        }
        #[cfg(feature = "fake")]
        crate::fake::set_dir(Dir::Saves, folder);
    }

    /// The player's settings file (a launcher profile's `settings.ini`, `LONGSHOT_PROFILE`, as host/options_path.c chose
    /// it), `None` when none was chosen.
    #[must_use]
    pub fn options_file() -> Option<PathBuf> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host's string is chosen once at the start of main and never freed.
            crate::host_str(unsafe { crate::ffi::hos_options_file() }).filter(|p| !p.is_empty()).map(PathBuf::from)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::switch("LONGSHOT_PROFILE")
                .filter(|p| !p.is_empty())
                .map(|p| PathBuf::from(p).join("settings").join("settings.ini"))
        }
    }

    /// A switch's value under the A/B within a run (`HOS_AB`): `normal` (the switch as read) unless the A/B names this
    /// switch and its side 1 runs now. One relaxed load when no A/B runs. `name` is the switch's name, a literal: the
    /// host keeps it by its address.
    #[must_use]
    pub fn ab_value(name: &'static core::ffi::CStr, normal: i32) -> i32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: an atomic read of the host's int (hos_ab_value's own load).
            let side = unsafe { crate::ffi::hos_ab_side_now.load(core::sync::atomic::Ordering::Relaxed) };
            if side < 0 {
                return normal;
            }
            // SAFETY: name is a NUL-terminated string that lives for the whole run.
            unsafe { crate::ffi::hos_ab_value_at(name.as_ptr(), normal, side) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::ab_value(name, normal)
        }
    }

    /// The picture's shape the host started the game at (`hos_aspect_ratio`, width over height), `None` when it has
    /// none or `HOS_ASPECT` chose it (a debugging switch: not the screen's shape).
    #[must_use]
    pub fn started_aspect() -> Option<f32> {
        if switch("HOS_ASPECT").is_some() {
            return None;
        }
        #[cfg(not(feature = "fake"))]
        // SAFETY: a float the host sets once before game_init, read after it.
        let a = unsafe { core::ptr::read_volatile(&raw const crate::ffi::hos_aspect_ratio) };
        #[cfg(feature = "fake")]
        let a = switch("LONGSHOT_FAKE_ASPECT").and_then(|t| t.parse::<f32>().ok()).unwrap_or(0.0);
        (a > 0.0).then_some(a)
    }

    /// An environment switch's value (`gpu/vk/switches.def`), `None` when it is not set.
    #[must_use]
    pub fn switch(name: &str) -> Option<String> {
        #[cfg(not(feature = "fake"))]
        {
            let name = crate::c_string(name);
            // SAFETY: a NUL-terminated name; the host returns null or the C library's string, copied at once.
            crate::host_str(unsafe { crate::ffi::hos_switch(name.as_ptr()) })
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::switch(name)
        }
    }
}

/// The control bridge (host/control.c): the developer's and the tests' commands and watches.
pub mod control {
    /// Whether the control bridge runs (with it off, what feeds it does nothing).
    #[must_use]
    pub fn on() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host's int flag, read atomically.
            unsafe { crate::ffi::hos_control_on.load(core::sync::atomic::Ordering::Relaxed) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::control_on()
        }
    }
}

/// The game's channel to the builder that started it (host/builder_channel.h, `LONGSHOT_BUILDER_CHANNEL`).
pub mod builder {
    /// A control bridge client the builder listens for and handed over (Linux an fd, Windows a handle value), given to
    /// the bridge (host/control.c), which owns it from then: `false` when it was not taken (the caller closes it).
    #[must_use]
    pub fn control_adopt(h: isize) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host takes the descriptor or handle.
            unsafe { crate::ffi::hos_control_adopt(h) == 1 }
        }
        #[cfg(feature = "fake")]
        {
            let _ = h;
            false
        }
    }

    /// Whether the game holds a channel to the builder that started it: a restart can then build the game.
    #[must_use]
    pub fn has_channel() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; reads the host's flag.
            unsafe { crate::ffi::bc_has_channel() == 1 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::builder_channel_on()
        }
    }

    /// The channel's ends, handed over once to their one owner (`longshot-game`'s `builder_link`, which says hello and
    /// holds the channel for the run): the read end and the write end, Linux the one SOCK_SEQPACKET socket's descriptor
    /// in both (one to close), Windows two pipes' handle values, the caller's to close. `None` when the game has no channel, or they were taken. After it,
    /// [`has_channel`] is `false` and [`restart_to_apply`] has no channel: the owner asks.
    #[must_use]
    pub fn take_ends() -> Option<(i64, i64)> {
        #[cfg(not(feature = "fake"))]
        {
            let (mut rd, mut wr) = (-1i64, -1i64);
            // SAFETY: two valid out-pointers; the host writes both only when it returns 1.
            (unsafe { crate::ffi::bc_take(&raw mut rd, &raw mut wr) } == 1).then_some((rd, wr))
        }
        #[cfg(feature = "fake")]
        {
            None
        }
    }

    /// Asks the builder to build the game again and start it (`restart_to_apply`), the game to exit normally after:
    /// `true` when the builder said yes. `false` with no channel (the game was not started by a builder, or another
    /// call took it) or when the builder did not answer yes. Blocks until the answer; once a run.
    #[must_use]
    pub fn restart_to_apply() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host opens, uses and closes the channel it claimed at the start.
            unsafe { crate::ffi::bc_restart_to_apply() == 1 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::builder_request("restart_to_apply")
        }
    }
}

/// Waits on a word another thread changes (WaitOnAddress, a futex).
pub mod sync {
    use core::sync::atomic::AtomicU32;

    /// Whether this system has the wait (an old Windows may not: then [`wait_on`] and [`wake_all`] do nothing).
    #[must_use]
    pub fn available() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call.
            unsafe { crate::ffi::hos_wait_bound() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            true
        }
    }

    /// Waits while `word` holds `expected`, until a [`wake_all`] on it or `ms` milliseconds (it may also return early).
    pub fn wait_on(word: &AtomicU32, expected: u32, ms: u32) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: word is a live atomic for the call; the host only reads it (and waits on its address).
        unsafe {
            crate::ffi::hos_wait_on(word.as_ptr(), expected, ms);
        }
        #[cfg(feature = "fake")]
        let _ = (word, expected, ms);
    }

    /// Wakes every [`wait_on`] on `word`.
    pub fn wake_all(word: &AtomicU32) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: the address of a live atomic; the host does not write it.
        unsafe {
            crate::ffi::hos_wake_all(word.as_ptr());
        }
        #[cfg(feature = "fake")]
        let _ = word;
    }
}

/// The guest threads' virtual cores and the scheduling trace.
pub mod sched {
    /// An event of the scheduling trace (`HOS_CHAIN`, host/hos.h's `HOS_CHAIN_*`).
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum Chain {
        /// A wait that blocks begins.
        Wait = 1,
        /// It ends.
        Woke = 2,
        /// A signal that can end one.
        Signal = 3,
    }

    /// The calling guest thread gives its virtual core up for a block, so another thread runs meanwhile: `true` when it
    /// held one, and then takes it back with [`vcore_back`] after the block.
    #[must_use]
    pub fn vcore_away() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a call on the calling thread's own state.
            unsafe { crate::ffi::hos_vcore_away() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            false
        }
    }

    /// The calling guest thread takes a virtual core back after [`vcore_away`] said it gave one up (this may wait).
    pub fn vcore_back() {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a call on the calling thread's own state.
        unsafe {
            crate::ffi::hos_vcore_back();
        }
    }

    /// An event of the scheduling trace, by its key (the word or block waited on); nothing unless `HOS_CHAIN` records.
    pub fn chain(kind: Chain, key: u64) {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: the host's int flag, read atomically.
            if unsafe { crate::ffi::hos_chain_on.load(core::sync::atomic::Ordering::Relaxed) } != 0 {
                // SAFETY: a value call.
                unsafe { crate::ffi::hos_chain_note(kind as i32, key, 0) };
            }
        }
        #[cfg(feature = "fake")]
        let _ = (kind, key);
    }

    /// A sleep of the calling guest thread the host did not make (the game side's own wait), for the FPS counter's
    /// Breakdown of where the frame's time went.
    pub fn note_slept(ns: i64) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call on the calling thread's counter.
        unsafe {
            crate::ffi::hos_note_slept(ns);
        }
        #[cfg(feature = "fake")]
        let _ = ns;
    }
}

/// The renderer's and the host's own options, still numbered (the game's settings are the game side's, by key).
pub mod options {
    /// The game side's value of an option the menu shows but the game side knows (`rx_option_set`: the Debug tab's
    /// inventory counts and Link's age).
    pub fn set_renderer(id: i32, value: i32) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a call into the renderer's option table; it takes its own lock.
        unsafe {
            crate::ffi::rx_option_set(id, value);
        }
        #[cfg(feature = "fake")]
        crate::fake::set_renderer_option(id, value);
    }

    /// Asks for the options file to be written again: a setting kept in it changed without the menu. The menu's
    /// writer runs on the calling thread (under the menu's lock), the game side's lines with it.
    pub fn changed() {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a call into the renderer's option table; it takes its own lock.
        unsafe {
            crate::ffi::hos_options_save();
        }
        #[cfg(feature = "fake")]
        crate::fake::options_changed();
    }
}

/// The controller, the keyboard and the mouse, as the game sees them.
///
/// The mods' controller (the pad as the game read it, a mod's replacement and presses, its rumble and its pointer
/// capture) is `host/game_host.h`'s `hos_pad_*`, `hos_pointer_*` and `hos_rumble_mod` (host/pad_mods.c,
/// host/pad_sdl.c). The host has buttons by the HID's bits and sticks of -32767 to 32767; [`Pad`] is the API's: its
/// buttons in the API's order ([`HID_BITS`] maps them) and its sticks -1 to 1.
pub mod input {
    use crate::ffi::HosPad;

    /// The HID's bit of each button, in the API's order (A, B, X, Y, L, R, ZL, ZR, Plus, Minus, the left stick's
    /// press, the right's, the d-pad's left, up, right, down): the bits of `host/game_host.h`'s `HosPad`.
    pub const HID_BITS: [u32; 16] = [0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 4, 5, 12, 13, 14, 15];

    /// How far an axis of the host's sticks reads, either way.
    const STICK_MAX: f32 = 32767.0;

    /// Buttons in the API's order as the HID's bits (bits past the 16 buttons dropped).
    #[must_use]
    pub fn hid_from_api(api: u32) -> u32 {
        HID_BITS.iter().enumerate().filter(|&(i, _)| api >> i & 1 != 0).fold(0, |acc, (_, &b)| acc | 1 << b)
    }

    /// The HID's button bits in the API's order (bits past the 16 buttons dropped).
    #[must_use]
    pub fn api_from_hid(hid: u32) -> u32 {
        HID_BITS.iter().enumerate().filter(|&(_, &b)| hid >> b & 1 != 0).fold(0, |acc, (i, _)| acc | 1 << i)
    }

    /// An axis of the host's sticks as the API's, -1 to 1.
    #[allow(clippy::cast_precision_loss)] // (at most 32768 either way: exact in an f32)
    fn axis_from_host(v: i32) -> f32 {
        (v as f32 / STICK_MAX).clamp(-1.0, 1.0)
    }

    /// An axis of the API's as the host's: held to -1 to 1, a value that is no number at rest.
    #[allow(clippy::cast_possible_truncation)] // (held to +-32767 first)
    fn axis_to_host(v: f32) -> i32 {
        if v.is_nan() { 0 } else { (v.clamp(-1.0, 1.0) * STICK_MAX) as i32 }
    }

    /// The host's record as the API's.
    fn pad_from_host(p: &HosPad) -> Pad {
        Pad {
            connected: i32::from(p.connected != 0),
            buttons: api_from_hid(p.buttons),
            stick: p.stick.map(axis_from_host),
        }
    }

    /// The API's record as the host's.
    fn pad_to_host(p: &Pad) -> HosPad {
        HosPad {
            connected: i32::from(p.connected != 0),
            buttons: hid_from_api(p.buttons),
            stick: p.stick.map(axis_to_host),
        }
    }

    /// The controller as the game reads it, as the mod API gives it.
    #[repr(C)]
    #[derive(Debug, Clone, Copy, Default, PartialEq)]
    pub struct Pad {
        /// 1 when a controller is connected.
        pub connected: i32,
        /// The buttons held, one bit each by the API's button order (`a` = bit 0 ... `dpadDown` = bit 15).
        pub buttons: u32,
        /// Left x, left y, right x, right y, each -1 to 1.
        pub stick: [f32; 4],
    }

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

    /// Reserve native item triggers until the custom selection ends and the player releases them.
    pub fn pad_item_use(selected: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host updates an atomic flag.
        unsafe {
            crate::ffi::hos_pad_item_use(i32::from(selected));
        }
        #[cfg(feature = "fake")]
        crate::fake::set_item_use(selected);
    }

    /// Starts or stops recording what the player holds each time the game reads the controller (`hos_pad_watch`).
    /// Stopping forgets the last read.
    pub fn pad_watch(on: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host stores atomics.
        unsafe {
            crate::ffi::hos_pad_watch(i32::from(on));
        }
        #[cfg(feature = "fake")]
        crate::fake::pad_watch(on);
    }

    /// The player's controller as the game last read it, before any mod (`hos_pad_last`), in the API's button order
    /// and with sticks of -1 to 1.
    #[must_use]
    pub fn pad_read() -> PadRead {
        let mut raw = HosPad::default();
        #[cfg(not(feature = "fake"))]
        // SAFETY: raw is a local the host writes whole.
        let r = unsafe { crate::ffi::hos_pad_last(&raw mut raw) };
        #[cfg(feature = "fake")]
        let r = crate::fake::pad_last(&mut raw);
        match r {
            1 => PadRead::Read(pad_from_host(&raw)),
            0 => PadRead::NotYet,
            _ => PadRead::Torn,
        }
    }

    /// What the game reads until the next call (`hos_pad_set`): `pad` in place of the player's when given, and the
    /// buttons in `consume` (the API's order) taken away either way. `None` and 0 give the game its own read back.
    /// What is set lapses 250 ms after it was set, so the caller sets it again each frame while it wants it.
    pub fn pad_publish(pad: Option<&Pad>, consume: u32) {
        let raw = pad.map(pad_to_host);
        let consume = hid_from_api(consume);
        #[cfg(not(feature = "fake"))]
        {
            let at = raw.as_ref().map_or(core::ptr::null(), core::ptr::from_ref);
            // SAFETY: at is null or points to a local the host copies before it returns.
            unsafe { crate::ffi::hos_pad_set(i32::from(raw.is_some()), at, consume) }
        }
        #[cfg(feature = "fake")]
        crate::fake::pad_set(raw, consume);
    }

    /// The motion the game is handed now (`hos_pad_motion`): `None` while it is handed a controller lying still
    /// (Motion controls off, no controller with a gyroscope, the window behind another).
    #[must_use]
    pub fn pad_motion() -> Option<Motion> {
        let (mut accel, mut gyro) = ([0f32; 3], [0f32; 3]);
        #[cfg(not(feature = "fake"))]
        // SAFETY: two local arrays of three floats the host writes.
        let r = unsafe { crate::ffi::hos_pad_motion(accel.as_mut_ptr(), gyro.as_mut_ptr()) };
        #[cfg(feature = "fake")]
        let r = crate::fake::pad_motion(&mut accel, &mut gyro);
        (r == 1).then_some(Motion { accel, gyro })
    }

    /// Whether a controller with a gyroscope is connected (`hos_sdl_gyro_status`): 2 one is, 1 the connected one has
    /// none, 0 no controller, -1 not known (the stand-in host: not known).
    #[must_use]
    pub fn gyro_status() -> i32 {
        let status: i32;
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host reads its own state.
            status = unsafe { crate::ffi::hos_sdl_gyro_status() };
        }
        #[cfg(feature = "fake")]
        {
            status = -1;
        }
        status
    }

    /// The kind of controller the player plays with (`hos_pad_device`), as Auto's button prompts tell it.
    #[must_use]
    pub fn pad_device() -> Device {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host reads its own records under their locks.
        let r = unsafe { crate::ffi::hos_pad_device() };
        #[cfg(feature = "fake")]
        let r = crate::fake::pad_device();
        Device::from_host(r)
    }

    /// A controller's motion as the game is handed it: the Switch's frame (x right, y away from the player, z out of
    /// the face), after the player's Motion rows.
    #[derive(Debug, Clone, Copy, Default, PartialEq)]
    pub struct Motion {
        /// The acceleration in G: gravity's pull and the controller's own (lying face up and still, (0, 0, -1)).
        pub accel: [f32; 3],
        /// The angular velocity about x, y and z, in turns a second.
        pub gyro: [f32; 3],
    }

    /// The kind of controller the player plays with (`HOS_PROMPT_*` of `gpu/vk/vk_api.h`, in its order).
    #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
    pub enum Device {
        /// A Switch controller (and the game's own icons).
        Switch,
        /// An Xbox controller, or one laid out as it is.
        Xbox,
        /// A PlayStation 4 controller.
        Ps4,
        /// A PlayStation 5 controller.
        Ps5,
        /// A Steam Deck, or a Steam Controller.
        SteamDeck,
        /// The keyboard and mouse: no controller.
        #[default]
        Keyboard,
    }

    impl Device {
        /// The host's number; one it does not know is the keyboard.
        #[must_use]
        pub fn from_host(v: i32) -> Self {
            match v {
                0 => Self::Switch,
                1 => Self::Xbox,
                2 => Self::Ps4,
                3 => Self::Ps5,
                4 => Self::SteamDeck,
                _ => Self::Keyboard,
            }
        }
    }

    /// A button (by the API's order) held for the game until `until_ns` (the host's clock): the later of this and
    /// what it had (`hos_pad_press`), or exactly that when `exact` (0 or before: let go; `hos_pad_press_set`). A
    /// number past the last button does nothing.
    pub fn pad_press(button: u32, until_ns: i64, exact: bool) {
        let Some(&bit) = HID_BITS.get(button as usize) else { return };
        let until_ns = if exact { until_ns.max(0) } else { until_ns };
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host checks the bit and stores atomics.
        unsafe {
            #[allow(clippy::cast_possible_wrap)] // (a bit number, 0 to 15)
            let bit = bit as i32;
            if exact {
                crate::ffi::hos_pad_press_set(bit, until_ns);
            } else {
                crate::ffi::hos_pad_press(bit, until_ns);
            }
        }
        #[cfg(feature = "fake")]
        crate::fake::pad_press(bit, until_ns, exact);
    }

    /// The Windows virtual key of a key's name as a keybind gives it (`"F6"`, `"A"`, `"Num1"`, `"Space"`, `"PageUp"`),
    /// `None` for a name that is none. The names are the keybind rows' (`api::manifest::setting::key_ok`).
    #[must_use]
    pub fn key_vk(name: &str) -> Option<u32> {
        const NAMED: [(&str, u32); 38] = [
            ("Backspace", 0x08),
            ("Tab", 0x09),
            ("Enter", 0x0D),
            ("Shift", 0x10),
            ("Ctrl", 0x11),
            ("Alt", 0x12),
            ("Space", 0x20),
            ("PageUp", 0x21),
            ("PageDown", 0x22),
            ("End", 0x23),
            ("Home", 0x24),
            ("Left", 0x25),
            ("Up", 0x26),
            ("Right", 0x27),
            ("Down", 0x28),
            ("Delete", 0x2E),
            ("Num*", 0x6A),
            ("Num+", 0x6B),
            ("Num-", 0x6D),
            ("Num.", 0x6E),
            ("Num/", 0x6F),
            ("LShift", 0xA0),
            ("RShift", 0xA1),
            ("LCtrl", 0xA2),
            ("RCtrl", 0xA3),
            ("LAlt", 0xA4),
            ("RAlt", 0xA5),
            (";", 0xBA),
            ("=", 0xBB),
            (",", 0xBC),
            ("-", 0xBD),
            (".", 0xBE),
            ("/", 0xBF),
            ("`", 0xC0),
            ("[", 0xDB),
            ("\\", 0xDC),
            ("]", 0xDD),
            ("'", 0xDE),
        ];
        let b = name.as_bytes();
        match b {
            [] => None,
            // (a letter or a digit: its own code)
            [c] if c.is_ascii_uppercase() || c.is_ascii_digit() => Some(u32::from(*c)),
            // (F1 to F24)
            [b'F', d @ b'1'..=b'9', rest @ ..] => {
                let n = match rest {
                    [] => u32::from(d - b'0'),
                    [e @ b'0'..=b'9'] => u32::from(d - b'0') * 10 + u32::from(e - b'0'),
                    _ => return None,
                };
                (1..=24).contains(&n).then_some(0x6F + n)
            }
            // (Num0 to Num9)
            [b'N', b'u', b'm', d @ b'0'..=b'9'] => Some(0x60 + u32::from(d - b'0')),
            _ => NAMED.iter().find(|(n, _)| *n == name).map(|&(_, vk)| vk),
        }
    }

    /// Whether a key, by a keybind's name ([`key_vk`]), is down for the game's window now; `None` for a name that is
    /// none. Every key reads up while the player's input is not the game's ([`input_taken`]).
    #[must_use]
    pub fn key_down(name: &str) -> Option<bool> {
        #[cfg(not(feature = "fake"))]
        {
            let vk = key_vk(name)?;
            // SAFETY: a value call; the host reads its keyboard's state.
            Some(unsafe { crate::ffi::hos_key_down(vk as i32) } != 0)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::key_down(name)
        }
    }

    /// Whether a key is down, the player's input the game's or not (an action's key closing its mod's focused window).
    #[must_use]
    pub fn key_held(name: &str) -> Option<bool> {
        #[cfg(not(feature = "fake"))]
        {
            let vk = key_vk(name)?;
            // SAFETY: a value call; the host reads its keyboard's state.
            Some(unsafe { crate::ffi::hos_key_held(vk as i32) } != 0)
        }
        #[cfg(feature = "fake")]
        {
            key_vk(name)?;
            Some(crate::fake::key_held(name).unwrap_or(false))
        }
    }

    /// Every key's presses since the last take, all taken at once (held or let go since: a tap shorter than a game frame,
    /// the control bridge's presses, are not lost). Taken once a frame, every frame: a press is never kept for a later
    /// reader, and every reader of a key sees its press.
    #[must_use]
    pub fn key_take_presses() -> KeyPresses {
        let mut out = [0u8; 32];
        #[cfg(not(feature = "fake"))]
        // SAFETY: out is the 32 bytes the host writes.
        unsafe {
            crate::ffi::hos_key_take_presses(out.as_mut_ptr());
        }
        #[cfg(feature = "fake")]
        for name in crate::fake::key_take_presses() {
            if let Some(vk) = key_vk(&name).filter(|v| *v < 256) {
                out[(vk >> 3) as usize] |= 1 << (vk & 7);
            }
        }
        KeyPresses(out)
    }

    /// The keys pressed since the last take ([`key_take_presses`]), by Windows virtual key.
    #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
    pub struct KeyPresses(pub [u8; 32]);

    impl KeyPresses {
        /// Whether the key of this name was pressed; false for a name that is no key's.
        #[must_use]
        pub fn has(&self, name: &str) -> bool {
            key_vk(name).filter(|v| *v < 256).is_some_and(|vk| self.0[(vk >> 3) as usize] & (1 << (vk & 7)) != 0)
        }
    }

    /// Whether the player's input is not the game's now (the Insert menu has it, or another window is in front).
    #[must_use]
    pub fn input_taken() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's flags.
            unsafe { crate::ffi::hos_input_taken() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::input_taken()
        }
    }

    /// A rumble on the player's controller, strength 0 to 1 (held there; a value that is no number is none), for
    /// `ms` (0 or less ends one), over the game's own, which resumes after it (`hos_rumble_mod`).
    pub fn rumble(strength: f64, ms: i32) {
        let strength = if strength.is_nan() { 0.0 } else { strength.clamp(0.0, 1.0) };
        let ms = ms.max(0);
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host stores one atomic word.
        unsafe {
            crate::ffi::hos_rumble_mod(strength, ms);
        }
        #[cfg(feature = "fake")]
        crate::fake::rumble(strength, ms);
    }

    /// The mouse's movement since the last call, the menu's sensitivity applied, while the window captures the mouse
    /// (`hos_pointer_motion`); `None` while it does not (what moved meanwhile is dropped).
    #[must_use]
    pub fn pointer_take() -> Option<(f64, f64)> {
        let (mut dx, mut dy) = (0.0, 0.0);
        #[cfg(not(feature = "fake"))]
        // SAFETY: dx and dy are locals.
        let captured = unsafe { crate::ffi::hos_pointer_motion(&raw mut dx, &raw mut dy) } != 0;
        #[cfg(feature = "fake")]
        let captured = crate::fake::pointer_take(&mut dx, &mut dy);
        captured.then_some((dx, dy))
    }

    /// The Debug tools' flight input: its axes as signed 16-bit fields, right from bit 0, forward from 16, up from 32.
    #[must_use]
    pub fn flight_axes() -> u64 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's word.
            unsafe { crate::ffi::hos_flight_input() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::input_state().flight
        }
    }

    /// The free camera's input: its axes as signed 16-bit fields (as [`flight_axes`]; turning from bit 32 and 48), and
    /// its height keys (-1, 0 or 1).
    #[must_use]
    pub fn free_camera_axes() -> (u64, i32) {
        #[cfg(not(feature = "fake"))]
        {
            let mut height = 0;
            // SAFETY: height is a local.
            let axes = unsafe { crate::ffi::hos_free_camera_input(&raw mut height) };
            (axes, height)
        }
        #[cfg(feature = "fake")]
        {
            let s = crate::fake::input_state();
            (s.free_camera, s.free_camera_height)
        }
    }

    /// Whether the left stick, as the game got it, is pushed (the player steers Link, not a scene's walk).
    #[must_use]
    pub fn move_stick_held() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's flag.
            unsafe { crate::ffi::hos_move_stick_held() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::input_state().move_stick_held
        }
    }

    /// Sticks for the game from the host (left x, y, right x, y; each -32767 to 32767), held for `hold_ms`: the latest
    /// call's.
    pub fn stick(lx: i32, ly: i32, rx: i32, ry: i32, hold_ms: i32) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::hos_hid_stick(lx, ly, rx, ry, hold_ms);
        }
        #[cfg(feature = "fake")]
        crate::fake::input_event(crate::fake::InputEvent::Stick([lx, ly, rx, ry], hold_ms));
    }

    /// A drag of the mouse in screen pixels for the game, as the camera's mouse turns a stick: the right stick when
    /// `right`, else the left.
    pub fn drag(dx: i32, dy: i32, right: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::hos_hid_drag(dx, dy, i32::from(right));
        }
        #[cfg(feature = "fake")]
        crate::fake::input_event(crate::fake::InputEvent::Drag(dx, dy, right));
    }

    /// Every held toggle (a button the player set to stay held) let go.
    pub fn clear_toggles() {
        #[cfg(not(feature = "fake"))]
        // SAFETY: sets the host's flag.
        unsafe {
            crate::ffi::hos_input_clear_toggles();
        }
        #[cfg(feature = "fake")]
        crate::fake::input_event(crate::fake::InputEvent::ClearToggles);
    }

    /// A mod's pointer capture holds the mouse (`true`): the game's mouse look leaves its movement, for
    /// [`pointer_take`]; or gives it back (`hos_pointer_hold`).
    pub fn pointer_hold(on: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call; the host stores a flag.
        unsafe {
            crate::ffi::hos_pointer_hold(i32::from(on));
        }
        #[cfg(feature = "fake")]
        crate::fake::pointer_hold(on);
    }
    #[cfg(test)]
    mod tests {
        use super::*;

        #[test]
        fn buttons_map_both_ways() {
            assert_eq!(hid_from_api(1), 1, "A is bit 0 either way");
            // (L and R: API 4 and 5, HID 6 and 7; the sticks' presses: API 10 and 11, HID 4 and 5)
            assert_eq!(hid_from_api(1 << 4 | 1 << 5), 1 << 6 | 1 << 7);
            assert_eq!(hid_from_api(1 << 10 | 1 << 11), 1 << 4 | 1 << 5);
            assert_eq!(hid_from_api(1 << 15), 1 << 15);
            assert_eq!(hid_from_api(1 << 16), 0, "no button past the sixteenth");
            assert_eq!(api_from_hid(1 << 20), 0, "the stick directions' bits are none of the buttons");
            for b in 0..16 {
                assert_eq!(api_from_hid(hid_from_api(1 << b)), 1 << b);
            }
            assert_eq!(api_from_hid(0xffff), 0xffff);
        }

        #[test]
        fn sticks_scale_and_hold_in_range() {
            assert_eq!(axis_to_host(1.0), 32767);
            assert_eq!(axis_to_host(-2.0), -32767);
            assert_eq!(axis_to_host(f32::NAN), 0);
            assert_eq!(axis_to_host(0.5), 16383);
            assert!((axis_from_host(32767) - 1.0).abs() < f32::EPSILON);
            assert!((axis_from_host(-32768) + 1.0).abs() < f32::EPSILON, "the HID's -32768 held to -1");
            assert!((axis_from_host(16384) - 0.5).abs() < 1e-4);
        }

        #[cfg(feature = "fake")]
        #[test]
        fn the_players_read_comes_back_in_the_apis_order() {
            use crate::fake;
            fake::reset();
            assert_eq!(pad_read(), PadRead::NotYet);
            pad_watch(true);
            assert!(fake::pad_watching());
            fake::set_pad(Some(HosPad { connected: 1, buttons: 1 << 6 | 1 << 4, stick: [32767, 0, -32767, 0] }));
            let PadRead::Read(p) = pad_read() else { panic!("a read") };
            assert_eq!(p.connected, 1);
            assert_eq!(p.buttons, 1 << 4 | 1 << 10, "L and the left stick's press");
            assert_eq!(p.stick, [1.0, 0.0, -1.0, 0.0]);
            fake::set_pad_torn(true);
            assert_eq!(pad_read(), PadRead::Torn);
            fake::set_pad_torn(false);
            pad_watch(false);
            assert_eq!(pad_read(), PadRead::NotYet, "stopping forgets the last read");
        }

        #[cfg(feature = "fake")]
        #[test]
        fn a_replacement_and_its_consumed_buttons_reach_the_host_as_hid_bits() {
            use crate::fake;
            fake::reset();
            let p = Pad { connected: 1, buttons: 1 << 5, stick: [0.5, -1.0, 0.0, 0.0] };
            pad_publish(Some(&p), 1 << 11);
            let (pad, consume) = fake::published_pad().expect("set");
            assert_eq!(pad, Some(HosPad { connected: 1, buttons: 1 << 7, stick: [16383, -32767, 0, 0] }));
            assert_eq!(consume, 1 << 5, "the right stick's press");
            pad_publish(None, 0);
            assert_eq!(fake::published_pad(), Some((None, 0)));
        }

        #[cfg(feature = "fake")]
        #[test]
        fn presses_go_to_the_buttons_hid_bit() {
            use crate::fake;
            fake::reset();
            pad_press(4, 500, false); // (L: HID bit 6)
            pad_press(4, 300, false);
            assert_eq!(fake::pad_presses()[6], 500, "the later end kept");
            pad_press(4, 300, true);
            assert_eq!(fake::pad_presses()[6], 300, "set to exactly that");
            pad_press(4, -5, true);
            assert_eq!(fake::pad_presses()[6], 0, "let go");
            pad_press(16, 500, false);
            assert_eq!(fake::pad_presses(), [0; 16], "no button past the last");
        }

        #[cfg(feature = "fake")]
        #[test]
        fn the_pointer_and_rumble_reach_the_host() {
            use crate::fake;
            fake::reset();
            assert_eq!(pointer_take(), None, "the window does not capture the mouse");
            fake::set_pointer(Some((3.0, -2.0)));
            pointer_hold(true);
            assert!(fake::pointer_held());
            assert_eq!(pointer_take(), Some((3.0, -2.0)));
            assert_eq!(pointer_take(), Some((0.0, 0.0)), "taken once");
            pointer_hold(false);
            assert!(!fake::pointer_held());
            rumble(1.5, 200);
            rumble(f64::NAN, -1);
            assert_eq!(fake::rumbles(), vec![(1.0, 200), (0.0, 0)]);
        }
    }
}

/// Input recordings (host/input_movie.c, issue 1113): what the game side records and a replay gives back.
pub mod movie {
    /// A menu choice of the mouse's, as a recording keeps it and gives it again in a replay.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum MenuChoice {
        /// The focus handed to a button (its guest address).
        Focus(u64),
        /// An item chosen on the Items page, by its key.
        ItemKey(String),
    }

    /// Whether a recording is recorded or played now: with none, nothing is read or copied for one.
    #[must_use]
    pub fn active() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's mode.
            unsafe { crate::ffi::hos_input_movie_active() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::movie_state().active
        }
    }

    /// Whether a recording is played now.
    #[must_use]
    pub fn playing() -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: reads the host's mode.
            unsafe { crate::ffi::hos_input_movie_playing() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::movie_state().playing
        }
    }

    /// The Debug tools' action to take at Link's update, given the one the game would take (`live`, 0 none): `live`
    /// unless a recording plays, which gives its own; and whether the live one was dropped for it.
    #[must_use]
    pub fn action(live: i32) -> (i32, bool) {
        #[cfg(not(feature = "fake"))]
        {
            let mut dropped = 0;
            // SAFETY: dropped is a local.
            let a = unsafe { crate::ffi::hos_input_movie_action(live, &raw mut dropped) };
            (a, dropped != 0)
        }
        #[cfg(feature = "fake")]
        {
            (live, false)
        }
    }

    /// The action the game took at Link's update, for a recording (0 none).
    pub fn action_taken(action: i32) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::hos_input_movie_action_taken(action);
        }
        #[cfg(feature = "fake")]
        let _ = action;
    }

    /// Link's position after his update, recorded as a mark or held to the recording's: where to put him back, when a
    /// replay asks for it.
    #[must_use]
    pub fn link(pos: [f32; 3]) -> Option<[f32; 3]> {
        #[cfg(not(feature = "fake"))]
        {
            let mut to = [0f32; 3];
            // SAFETY: both point at three floats of ours.
            (unsafe { crate::ffi::hos_input_movie_link(pos.as_ptr(), to.as_mut_ptr()) } != 0).then_some(to)
        }
        #[cfg(feature = "fake")]
        {
            let _ = pos;
            None
        }
    }

    /// The game clock in 60ths of a second while a recording is recorded or played (decisions by time then fall on the
    /// same game frame in a replay); `None` with none.
    #[must_use]
    pub fn clock() -> Option<f64> {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host reads the game's clock with its own checks.
            let c = unsafe { crate::ffi::hos_input_movie_clock() };
            (c >= 0.0).then_some(c)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::movie_state().clock
        }
    }

    /// A menu choice the mouse made on this screen, recorded.
    pub fn menu(screen: u64, choice: &MenuChoice) {
        #[cfg(not(feature = "fake"))]
        {
            match choice {
                MenuChoice::Focus(button) => {
                    // SAFETY: a value call; no key.
                    unsafe { crate::ffi::hos_input_movie_menu(1, screen, *button, core::ptr::null()) };
                }
                MenuChoice::ItemKey(key) => {
                    let k = crate::c_string(key);
                    // SAFETY: a NUL-terminated key, copied by the host.
                    unsafe { crate::ffi::hos_input_movie_menu(2, screen, 0, k.as_ptr()) };
                }
            }
        }
        #[cfg(feature = "fake")]
        crate::fake::movie_menu(screen, choice.clone());
    }

    /// The next of a playing recording's menu choices for this screen at this frame; answer each with [`menu_done`].
    #[must_use]
    pub fn menu_take(screen: u64) -> Option<MenuChoice> {
        #[cfg(not(feature = "fake"))]
        {
            let mut m = crate::ffi::MovieMenu { f: 0, kind: 0, used: 0, screen: 0, button: 0, key: [0; 64] };
            // SAFETY: m is ours; the host fills it.
            if unsafe { crate::ffi::hos_input_movie_menu_take(screen, &raw mut m) } == 0 {
                return None;
            }
            m.key[63] = 0;
            Some(if m.kind == 1 {
                MenuChoice::Focus(m.button)
            } else {
                // SAFETY: key ends in a NUL (set above).
                MenuChoice::ItemKey(unsafe { core::ffi::CStr::from_ptr(m.key.as_ptr()) }.to_string_lossy().into_owned())
            })
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::movie_menu_take(screen)
        }
    }

    /// One player camera update's decisions (`MovieCam`): filled by [`cam_begin`], given back to [`cam_end`].
    pub use crate::ffi::MovieCam as Cam;

    /// At each player camera update, before it decides: -1 nothing recorded or played; 0 recording (`c.n` set: fill
    /// the rest and give it to [`cam_end`]); 1 playing (`c` the recording's: on or not, free, held and the turn).
    /// `block` the guest address of the camera's state block (14 words from +0x178), which a replay may put back;
    /// `inputs` that of its inputs (13 words), `None` when their object is not there.
    pub fn cam_begin(c: &mut Cam, block: u64, inputs: Option<u64>) -> i32 {
        #[cfg(not(feature = "fake"))]
        {
            let Some(b) = crate::mem::range(block, 14 * 4) else { return -1 };
            let i =
                inputs.and_then(|a| crate::mem::range(a, 13 * 4)).map_or(core::ptr::null_mut(), |p| p.as_ptr().cast());
            // SAFETY: c is ours; block and inputs point at as many words of the guest window (or inputs is null), which
            // lives for the whole run; the host reads and may write them, on the game's thread, as the guest does.
            unsafe { crate::ffi::hos_input_movie_cam_begin(c, b.as_ptr().cast(), i) }
        }
        #[cfg(feature = "fake")]
        {
            let _ = (c, block, inputs);
            -1
        }
    }

    /// The camera update's decisions, recorded (after a [`cam_begin`] that gave 0 or 1).
    pub fn cam_end(c: &Cam) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: c is ours, read by the host.
        unsafe {
            crate::ffi::hos_input_movie_cam_end(c);
        }
        #[cfg(feature = "fake")]
        let _ = c;
    }

    /// Whether the choice [`menu_take`] gave was met (given to the game) or not.
    pub fn menu_done(met: bool) {
        #[cfg(not(feature = "fake"))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::hos_input_movie_menu_done(i32::from(met));
        }
        #[cfg(feature = "fake")]
        let _ = met;
    }
}

/// The free mouse in the game's own menus (host/display.c). Windows only, as the game's menus' mouse is: elsewhere the
/// host has none of it, no pointer is had and nothing is held.
pub mod mouse {
    /// The free mouse over the game's menus, as [`game_pointer`] reads it.
    #[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
    pub struct Pointer {
        /// Its position, in the window's client pixels.
        pub x: i32,
        /// Its position, in the window's client pixels.
        pub y: i32,
        /// The window's width.
        pub width: i32,
        /// The window's height.
        pub height: i32,
        /// The buttons pressed since the last read (`HOS_MOUSE_*`: 1 left, 2 right, 4 middle); none while hidden.
        pub pressed: u32,
        /// The wheel's notches since the last read.
        pub wheel: i32,
        /// The cursor is hidden (the pad is in use): the wheel only, the position is not one to point with.
        pub hidden: bool,
    }

    /// The native mouse camera's host half (host/mouse_native.c): its switches and rows, the mouse's motion, and the
    /// handshake with the controller's reads. The game side's mouse look (game-core's `camera::mouse`) turns the camera.
    pub mod camera {
        /// Whether the native mouse camera is on (the menu's Mouse camera, or `HOS_MOUSE_NATIVE`).
        #[must_use]
        pub fn on() -> bool {
            #[cfg(not(feature = "fake"))]
            // SAFETY: a value call.
            unsafe {
                crate::ffi::hos_mouse_cam_on() != 0
            }
            #[cfg(feature = "fake")]
            false
        }

        /// Whether the mouse's left and right (`vertical` false) or up and down motion is inverted.
        #[must_use]
        pub fn inverted(vertical: bool) -> bool {
            #[cfg(not(feature = "fake"))]
            // SAFETY: a value call.
            unsafe {
                crate::ffi::hos_mouse_cam_invert(i32::from(vertical)) != 0
            }
            #[cfg(feature = "fake")]
            {
                let _ = vertical;
                false
            }
        }

        /// The menu's Mouse sensitivity (1 the default).
        #[must_use]
        pub fn sensitivity() -> f64 {
            #[cfg(not(feature = "fake"))]
            // SAFETY: a value call.
            unsafe {
                crate::ffi::hos_mouse_sensitivity()
            }
            #[cfg(feature = "fake")]
            1.0
        }

        /// The player camera is not the view now: the stick takes the mouse's next motion at once.
        pub fn away() {
            #[cfg(not(feature = "fake"))]
            // SAFETY: a value call.
            unsafe {
                crate::ffi::hos_mouse_cam_away();
            }
        }

        /// The player camera is the view and ran now, in `state`: `true` when it had not for 150 ms.
        #[must_use]
        pub fn ran(state: u32) -> bool {
            #[cfg(not(feature = "fake"))]
            // SAFETY: a value call.
            #[allow(clippy::cast_possible_wrap, reason = "the C keeps the state as the guest's 32-bit word")]
            unsafe {
                crate::ffi::hos_mouse_cam_ran(state as i32) != 0
            }
            #[cfg(feature = "fake")]
            {
                let _ = state;
                false
            }
        }

        /// Whether the game gives the camera free control now (no menu, item wheel, lock-on or aim).
        #[must_use]
        pub fn free() -> bool {
            #[cfg(not(feature = "fake"))]
            // SAFETY: a value call.
            unsafe {
                crate::ffi::hos_mouse_cam_free() != 0
            }
            #[cfg(feature = "fake")]
            false
        }

        /// Whether the player's own right stick (the camera's keys, a pad) turns the camera this frame.
        #[must_use]
        pub fn stick_held() -> bool {
            #[cfg(not(feature = "fake"))]
            // SAFETY: a value call.
            unsafe {
                crate::ffi::hos_mouse_cam_held() != 0
            }
            #[cfg(feature = "fake")]
            false
        }

        /// The mouse's motion in counts since the last take (a test script's `MX=`, `MY=` added), when it is captured;
        /// `None` while it is not captured, or a mod's pointer capture holds it (its motion then left alone).
        #[must_use]
        pub fn take() -> Option<(i32, i32)> {
            #[cfg(not(feature = "fake"))]
            {
                let (mut dx, mut dy) = (0, 0);
                // SAFETY: both point at locals.
                (unsafe { crate::ffi::hos_mouse_cam_take(&raw mut dx, &raw mut dy) } != 0).then_some((dx, dy))
            }
            #[cfg(feature = "fake")]
            None
        }
    }

    /// One of the game's menus is open this frame: the free mouse is its.
    pub fn game_menu() {
        #[cfg(all(windows, not(feature = "fake")))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::hos_mouse_game_menu();
        }
    }

    /// The frames go on with none of the game's menus open: the mouse goes back.
    pub fn game_menu_gone() {
        #[cfg(all(windows, not(feature = "fake")))]
        // SAFETY: a value call.
        unsafe {
            crate::ffi::hos_mouse_game_menu_gone();
        }
    }

    /// The free mouse over the game's menus; `None` while the Insert menu has it or it is outside the window.
    #[must_use]
    pub fn game_pointer() -> Option<Pointer> {
        #[cfg(all(not(windows), not(feature = "fake")))]
        {
            None
        }
        #[cfg(all(windows, not(feature = "fake")))]
        {
            let (mut x, mut y, mut width, mut height, mut pressed, mut wheel) = (0, 0, 0, 0, 0u32, 0);
            // SAFETY: every pointer is to a local.
            let got = unsafe {
                crate::ffi::hos_mouse_game_pointer(
                    &raw mut x,
                    &raw mut y,
                    &raw mut width,
                    &raw mut height,
                    &raw mut pressed,
                    &raw mut wheel,
                )
            };
            (got != 0).then_some(Pointer { x, y, width, height, pressed, wheel, hidden: got == 2 })
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::mouse_state().pointer
        }
    }

    /// The wheel's notches since the last call (positive away from the player), for a screen that takes only the wheel.
    #[must_use]
    pub fn wheel_take() -> i32 {
        #[cfg(all(not(windows), not(feature = "fake")))]
        {
            0
        }
        #[cfg(all(windows, not(feature = "fake")))]
        {
            // SAFETY: a value call.
            unsafe { crate::ffi::hos_mouse_wheel_take() }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::mouse_wheel_take()
        }
    }

    /// Whether the left button is held now.
    #[must_use]
    pub fn left_held() -> bool {
        #[cfg(all(not(windows), not(feature = "fake")))]
        {
            false
        }
        #[cfg(all(windows, not(feature = "fake")))]
        {
            // SAFETY: a value call.
            unsafe { crate::ffi::hos_mouse_left_held() != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::mouse_state().left_held
        }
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
            unsafe { crate::ffi::hos_free(p.cast()) };
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).filter(|b| b.len() <= limit)
        }
    }

    /// Up to `n` bytes of a file from `offset` (fewer at its end, none past it), `None` when there is none or it
    /// could not be read. A file the .nup keeps as a zstd frame gives its decoded bytes.
    #[must_use]
    pub fn read_at(rel: &str, offset: u64, n: usize) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            // SAFETY: a NUL-terminated path; the host returns null or a file it owns until it is closed.
            let f = unsafe { crate::ffi::hos_romfs_open(r.as_ptr()) };
            if f.is_null() {
                return None;
            }
            let mut out = vec![0u8; n];
            let mut got = 0usize;
            let mut ok = true;
            while got < n {
                // SAFETY: f is open; the buffer has n - got bytes from got.
                let k = unsafe {
                    crate::ffi::hos_romfs_file_read(
                        f,
                        offset.saturating_add(got as u64),
                        out[got..].as_mut_ptr().cast(),
                        (n - got) as u64,
                    )
                };
                match usize::try_from(k) {
                    Ok(0) => break,
                    Ok(k) => got += k.min(n - got),
                    Err(_) => {
                        ok = false;
                        break;
                    }
                }
            }
            // SAFETY: f was opened above and is not used again.
            unsafe { crate::ffi::hos_romfs_file_close(f) };
            out.truncate(got);
            ok.then_some(out)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).map(|b| {
                let from = usize::try_from(offset).unwrap_or(usize::MAX).min(b.len());
                b[from..from + (b.len() - from).min(n)].to_vec()
            })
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
            let got =
                unsafe { crate::ffi::hos_romfs_head(r.as_ptr(), out.as_mut_ptr().cast(), n, core::ptr::null_mut()) };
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
        read_zs_named(rel, limit, None)
    }

    /// [`read_zs`], a frame that names no dictionary (its id left out, as some of the game's files are) decoded with
    /// the game's dictionary `named` (`bcett.byml.zsdic` for a map file); `None`: such a frame is not read.
    #[must_use]
    pub fn read_zs_named(rel: &str, limit: usize, named: Option<&str>) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            let dict = named.map(crate::c_string);
            let mut n = 0usize;
            // SAFETY: NUL-terminated strings (or null) and a local; the host returns null or a malloc'd buffer of n
            // bytes.
            let p = unsafe {
                crate::ffi::hos_zs_read_romfs_named(
                    r.as_ptr(),
                    &raw mut n,
                    limit,
                    dict.as_ref().map_or(core::ptr::null(), |d| d.as_ptr()),
                )
            };
            if p.is_null() {
                return None;
            }
            // SAFETY: p holds n bytes the host allocated for us; copied, then freed with the host's free.
            let out = unsafe { core::slice::from_raw_parts(p, n) }.to_vec();
            // SAFETY: p came from the host's allocator and is not used again.
            unsafe { crate::ffi::hos_free(p.cast()) };
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            let _ = named;
            crate::fake::romfs_get(rel).filter(|b| b.len() <= limit)
        }
    }

    /// The first `want` bytes of a `.zs` file decoded (fewer when it decodes to fewer), as it streams: the rest of the
    /// file is never read nor decoded (the texture index reads each texture file's header so). `None` when there is no
    /// such file or it is not a frame this reads. The stand-in host's RomFS files are taken as decoded already.
    #[must_use]
    pub fn zs_head(rel: &str, want: usize) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            struct Take {
                out: Vec<u8>,
                want: usize,
            }
            extern "C" fn piece(arg: *mut core::ffi::c_void, p: *const u8, n: usize) -> core::ffi::c_int {
                // SAFETY: arg is the Take below, alive for the call and not otherwise borrowed while the host runs;
                // p holds n bytes the host decoded.
                let (t, s) = unsafe { (&mut *arg.cast::<Take>(), core::slice::from_raw_parts(p, n)) };
                let k = n.min(t.want - t.out.len());
                t.out.extend_from_slice(&s[..k]);
                core::ffi::c_int::from(t.out.len() < t.want)
            }
            let r = crate::c_string(rel);
            let mut t = Take { out: Vec::with_capacity(want), want };
            if want == 0 {
                return Some(Vec::new());
            }
            // SAFETY: a NUL-terminated path, a callback of the host's type and its argument, alive for the call. The
            // stream returns 0 when the callback stopped it, as it does once `want` bytes came: what came is the head.
            unsafe { crate::ffi::hos_zs_romfs_stream(r.as_ptr(), piece, (&raw mut t).cast()) };
            (!t.out.is_empty()).then_some(t.out)
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).map(|b| b[..b.len().min(want)].to_vec())
        }
    }

    /// A `.zs` file of the RomFS decoded as it streams, each piece handed to `piece` in order (`false` from it stops
    /// the stream): `true` when the whole file came and `piece` took every part. The stand-in host's RomFS files are
    /// taken as decoded already, in one piece.
    pub fn zs_stream(rel: &str, mut piece: impl FnMut(&[u8]) -> bool) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            type Piece<'a> = &'a mut dyn FnMut(&[u8]) -> bool;
            extern "C" fn each(arg: *mut core::ffi::c_void, p: *const u8, n: usize) -> core::ffi::c_int {
                // SAFETY: arg is the Piece below, alive for the call; p holds n bytes the host decoded.
                let (f, s) = unsafe { (&mut *arg.cast::<Piece<'_>>(), core::slice::from_raw_parts(p, n)) };
                core::ffi::c_int::from(f(s))
            }
            let r = crate::c_string(rel);
            let mut f: Piece<'_> = &mut piece;
            // SAFETY: a NUL-terminated path, a callback of the host's type and its argument, alive for the call.
            unsafe { crate::ffi::hos_zs_romfs_stream(r.as_ptr(), each, (&raw mut f).cast()) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).is_some_and(|b| piece(&b))
        }
    }

    /// The size a `.zs` file decodes to, as its frame says; 0 when there is none. The stand-in host's RomFS files are
    /// taken as decoded already.
    #[must_use]
    pub fn zs_content_size(rel: &str) -> u64 {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            // SAFETY: a NUL-terminated path; the host reads the frame's head.
            unsafe { crate::ffi::hos_zs_romfs_content_size(r.as_ptr()) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).map_or(0, |b| b.len() as u64)
        }
    }

    /// zstd bytes (a `.zs` file's, read elsewhere: a mod's layer) decoded with the game's dictionaries, a frame that
    /// names none with the dictionary `named` (`bcett.byml.zsdic`); `None` when they are not a frame this decodes, its
    /// dictionary is not the game's, or they decode to more than `limit` bytes. The stand-in host takes them as
    /// decoded already.
    #[must_use]
    pub fn zs_decode_named(z: &[u8], limit: usize, named: Option<&str>) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            let dict = named.map(crate::c_string);
            let mut n = 0usize;
            // SAFETY: z.len() bytes at z, a NUL-terminated name (or null) and a local; the host returns null or a
            // malloc'd buffer of n bytes.
            let p = unsafe {
                crate::ffi::hos_zs_decode_named(
                    z.as_ptr(),
                    z.len(),
                    &raw mut n,
                    limit,
                    dict.as_ref().map_or(core::ptr::null(), |d| d.as_ptr()),
                )
            };
            if p.is_null() {
                return None;
            }
            // SAFETY: p holds n bytes the host allocated for us; copied, then freed with the host's free.
            let out = unsafe { core::slice::from_raw_parts(p, n) }.to_vec();
            // SAFETY: p came from the host's allocator and is not used again.
            unsafe { crate::ffi::hos_free(p.cast()) };
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            let _ = named;
            (z.len() <= limit).then(|| z.to_vec())
        }
    }

    /// A read of a RomFS file made later, on another thread (a mod's `romfs.load`, off the game's main thread). The
    /// host's index serves any thread; the stand-in host keeps its RomFS on the test's own thread, so a fake read
    /// takes the file's bytes when it is made, and reads those.
    #[derive(Debug)]
    pub struct Later {
        #[cfg(not(feature = "fake"))]
        rel: String,
        #[cfg(feature = "fake")]
        bytes: Option<Vec<u8>>,
    }

    impl Later {
        /// The read of `rel`, to be made later (the thread that makes it calls [`Later::read`] or
        /// [`Later::read_zs`]).
        #[must_use]
        pub fn new(rel: &str) -> Self {
            Self {
                #[cfg(not(feature = "fake"))]
                rel: rel.to_owned(),
                #[cfg(feature = "fake")]
                bytes: crate::fake::romfs_get(rel),
            }
        }

        /// The file whole ([`read`]), on the thread that calls it.
        #[must_use]
        pub fn read(self, limit: usize) -> Option<Vec<u8>> {
            #[cfg(not(feature = "fake"))]
            {
                read(&self.rel, limit)
            }
            #[cfg(feature = "fake")]
            {
                self.bytes.filter(|b| b.len() <= limit)
            }
        }

        /// The `.zs` file decoded whole ([`read_zs_named`]), on the thread that calls it.
        #[must_use]
        pub fn read_zs(self, limit: usize, named: Option<&str>) -> Option<Vec<u8>> {
            #[cfg(not(feature = "fake"))]
            {
                read_zs_named(&self.rel, limit, named)
            }
            #[cfg(feature = "fake")]
            {
                let _ = named;
                self.bytes.filter(|b| b.len() <= limit)
            }
        }
    }

    /// A path's spelling in the RomFS (a file or a folder), its letters in any case (a mod's path in another case
    /// than the game's), `None` when there is none.
    #[must_use]
    pub fn case(rel: &str) -> Option<String> {
        #[cfg(not(feature = "fake"))]
        {
            let r = crate::c_string(rel);
            let mut out = vec![0 as core::ffi::c_char; 4096];
            // SAFETY: a NUL-terminated path and a buffer of out.len() bytes.
            if unsafe { crate::ffi::hos_romfs_case(r.as_ptr(), out.as_mut_ptr(), out.len()) } == 0 {
                return None;
            }
            // SAFETY: the host wrote a NUL-terminated path into out (zeroed, so it ends anyway).
            Some(unsafe { core::ffi::CStr::from_ptr(out.as_ptr()) }.to_string_lossy().into_owned())
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::romfs_get(rel).map(|_| rel.to_owned())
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

/// The renderer's CPU texture decoder, for an upscale recipe's job (the game's own pictures of its textures).
pub mod textures {
    /// What the decoder made of a texture's level 0.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum Decoded {
        /// RGBA8, its values as stored.
        Done(Vec<u8>),
        /// A format it does not take (float, signed, 16-bit).
        NotTaken,
        /// Data shorter than the level, or a size it refuses.
        Bad,
        /// No decoder yet: the renderer may still load (ask again later).
        Later,
        /// No decoder, and there will be none.
        Never,
    }

    /// Level 0 of a texture (its BRTI's format, `width` x `height`, its blocks' height as log2 of GOBs, its data)
    /// made RGBA8. The stand-in host has no renderer: [`Decoded::Never`].
    #[must_use]
    pub fn decode(format: u32, width: u32, height: u32, gobs: u32, data: &[u8]) -> Decoded {
        #[cfg(not(feature = "fake"))]
        {
            let Some(n) = (width as usize).checked_mul(height as usize).and_then(|n| n.checked_mul(4)) else {
                return Decoded::Bad;
            };
            if width > 16384 || height > 16384 {
                return Decoded::Bad;
            }
            let mut rgba = vec![0u8; n];
            // SAFETY: data and rgba are live buffers of the sizes given (rgba width * height * 4 bytes, as the
            // decoder writes).
            let r = unsafe {
                crate::ffi::hos_texture_decode(
                    format,
                    width,
                    height,
                    gobs,
                    data.as_ptr().cast(),
                    data.len() as u64,
                    rgba.as_mut_ptr(),
                )
            };
            match r {
                1 => Decoded::Done(rgba),
                0 => Decoded::NotTaken,
                -2 => Decoded::Later,
                -3 => Decoded::Never,
                _ => Decoded::Bad,
            }
        }
        #[cfg(feature = "fake")]
        {
            let _ = (format, width, height, gobs, data);
            Decoded::Never
        }
    }
}

/// The game folder's own files.
pub mod files {
    use std::path::Path;

    /// A host file read and decoded whole (a `.zs` file of a mod's layer, with the game's dictionaries), at most
    /// `limit` bytes decoded; `None` when it is missing, larger, or not zstd.
    #[must_use]
    pub fn zs_read(path: &Path, limit: usize) -> Option<Vec<u8>> {
        #[cfg(not(feature = "fake"))]
        {
            let p = crate::c_string(&path.to_string_lossy());
            let mut n = 0usize;
            // SAFETY: a NUL-terminated path and a local; the host returns null or a malloc'd buffer of n bytes.
            let data = unsafe { crate::ffi::hos_zs_read(p.as_ptr(), &raw mut n, limit) };
            if data.is_null() {
                return None;
            }
            // SAFETY: data holds n bytes the host allocated; copied, then freed with the host's free.
            let out = unsafe { core::slice::from_raw_parts(data, n) }.to_vec();
            // SAFETY: data came from the host's allocator and is not used again.
            unsafe { crate::mem::free_host(data.cast()) };
            Some(out)
        }
        #[cfg(feature = "fake")]
        {
            let _ = limit;
            std::fs::read(path).ok()
        }
    }

    /// The size a host `.zs` file decodes to, as its frame says (4 times its bytes when the frame does not say, its
    /// bytes when it is no frame); 0 when there is no such file.
    #[must_use]
    pub fn zs_content_size(path: &Path) -> u64 {
        #[cfg(not(feature = "fake"))]
        {
            let p = crate::c_string(&path.to_string_lossy());
            // SAFETY: a NUL-terminated path; the host reads the file's head.
            unsafe { crate::ffi::hos_zs_content_size(p.as_ptr()) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::written(path)
                .map(|b| b.len() as u64)
                .or_else(|| std::fs::metadata(path).ok().map(|m| m.len()))
                .unwrap_or(0)
        }
    }

    /// `data` written as a zstd frame (raw blocks, which the game's decoder reads without its dictionaries) whole or
    /// not at all: `true` when written.
    #[must_use]
    pub fn zs_write(path: &Path, data: &[u8]) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // (a path that is not Unicode is not written: a lossy one would be another file)
            let Some(text) = path.to_str() else { return false };
            let p = crate::c_string(text);
            // SAFETY: a NUL-terminated path and a slice that outlives the call.
            unsafe { crate::ffi::hos_zs_write(p.as_ptr(), data.as_ptr(), data.len()) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::write_file(path, data);
            true
        }
    }

    /// The save folder's host path (`/` separators), `None` before the game mounted it.
    #[must_use]
    pub fn save_root() -> Option<String> {
        #[cfg(not(feature = "fake"))]
        {
            let mut buf = vec![0 as core::ffi::c_char; 4096];
            // SAFETY: buf is writable for its length; the host holds the save folder until hos_fs_save_end.
            if unsafe { crate::ffi::hos_fs_save_root(buf.as_mut_ptr(), buf.len()) } == 0 {
                return None;
            }
            // SAFETY: the host wrote a NUL-terminated path into buf.
            let root = unsafe { core::ffi::CStr::from_ptr(buf.as_ptr()) }.to_string_lossy().replace('\\', "/");
            // SAFETY: pairs the hos_fs_save_root above.
            unsafe { crate::ffi::hos_fs_save_end() };
            Some(root)
        }
        #[cfg(feature = "fake")]
        {
            None
        }
    }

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
            unsafe { crate::ffi::hos_write_whole(p.as_ptr(), data.as_ptr().cast(), data.len()) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::write_file(path, data);
            true
        }
    }

    /// A change of the trust file (`trust.json`) asked of the process sandbox's broker, for a confined game that
    /// cannot write it: `Some(true)` kept, `Some(false)` refused or failed (the broker keeps only a narrowing, a grant
    /// taken back), `None` no broker (the game writes the file itself). Waits for the answer, at most 5 s.
    #[must_use]
    pub fn trust_set(id: &str, key: &str, value: &str) -> Option<bool> {
        #[cfg(not(feature = "fake"))]
        {
            let (i, k, v) = (crate::c_string(id), crate::c_string(key), crate::c_string(value));
            // SAFETY: three NUL-terminated strings that outlive the call.
            match unsafe { crate::ffi::hos_trust_set(i.as_ptr(), k.as_ptr(), v.as_ptr()) } {
                r if r < 0 => None,
                r => Some(r == 1),
            }
        }
        #[cfg(feature = "fake")]
        {
            let _ = (id, key, value);
            None
        }
    }
}

/// The mods' network engine (`host/net_link.c` over `host/broker_net.c`): WebSockets, HTTPS and the system mods' local
/// IPC. The game side calls it at the acquire phase, one call at a time; nothing here waits on the network. With the
/// feature `fake`, an in-memory engine a test scripts ([`crate::fake::net`]).
pub mod net {
    #[cfg(not(feature = "fake"))]
    use core::ffi::c_int;

    /// What a connection is (`HOS_NET_FETCH`, `HOS_NET_WEBSOCKET`, `HOS_NET_IPC`).
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum Kind {
        /// One HTTPS request.
        Fetch = 0,
        /// A WebSocket.
        WebSocket = 1,
        /// A local endpoint (`longshot/ipc`).
        Ipc = 2,
    }

    /// An event's result (`HOS_NET_OK`, `HOS_NET_E_*`): `NetError`'s reason by name.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum NetResult {
        /// It went well.
        Ok,
        /// The origin is not one the mod was granted.
        Refused,
        /// The host is on the player's own network and the mod has no `net.lan`.
        Address,
        /// A redirect to an origin not granted, or too many.
        Redirect,
        /// Tried, and it failed.
        Failed,
        /// It took too long.
        Timeout,
        /// A limit of the engine's.
        Limit,
        /// No engine.
        Unavailable,
    }

    impl NetResult {
        /// The result of a host code (an unknown one is `Failed`).
        #[must_use]
        pub fn from_code(code: i32) -> Self {
            match code {
                0 => NetResult::Ok,
                1 => NetResult::Refused,
                2 => NetResult::Address,
                3 => NetResult::Redirect,
                5 => NetResult::Timeout,
                6 => NetResult::Limit,
                7 => NetResult::Unavailable,
                _ => NetResult::Failed,
            }
        }

        /// Its host code.
        #[must_use]
        pub fn code(self) -> i32 {
            match self {
                NetResult::Ok => 0,
                NetResult::Refused => 1,
                NetResult::Address => 2,
                NetResult::Redirect => 3,
                NetResult::Failed => 4,
                NetResult::Timeout => 5,
                NetResult::Limit => 6,
                NetResult::Unavailable => 7,
            }
        }

        /// `NetError`'s reason: `"refused"`, `"address"` ... (`"ok"` for [`NetResult::Ok`]).
        #[must_use]
        pub fn name(self) -> &'static str {
            match self {
                NetResult::Ok => "ok",
                NetResult::Refused => "refused",
                NetResult::Address => "address",
                NetResult::Redirect => "redirect",
                NetResult::Failed => "failed",
                NetResult::Timeout => "timeout",
                NetResult::Limit => "limit",
                NetResult::Unavailable => "unavailable",
            }
        }
    }

    /// What one mod may reach, as the engine is told it.
    #[derive(Debug, Clone, PartialEq, Eq, Default)]
    pub struct Grant {
        /// Its id (`"owner/name"`).
        pub id: String,
        /// Any origin (`net:*`).
        pub any: bool,
        /// Its own network's addresses (`net.lan`).
        pub lan: bool,
        /// Its granted origins (`"wss://host[:port]"`, lower case).
        pub origins: Vec<String>,
        /// Its manifest's IPC endpoints' patterns.
        pub ipc: Vec<String>,
    }

    impl Grant {
        /// Nothing: what withdraws a mod's grant.
        #[must_use]
        pub fn nothing(id: &str) -> Self {
            Grant { id: id.to_owned(), ..Grant::default() }
        }
    }

    /// A connection asked for.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub struct Open {
        /// What it is.
        pub kind: Kind,
        /// Its URL (an endpoint for IPC).
        pub url: String,
        /// A fetch's method.
        pub method: String,
        /// A fetch's headers, `"name: value\n"` lines.
        pub headers: String,
        /// A WebSocket's protocols, `"a, b"`.
        pub protocols: String,
        /// A fetch's body.
        pub body: Vec<u8>,
        /// A fetch's whole request, a handshake, an IPC connect.
        pub timeout_ms: u32,
    }

    /// What an event says (`HOS_NET_EV_*`).
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum EventKind {
        /// The connection opened (or failed to: its result).
        Opened,
        /// A message, a fetch's body, or an IPC connection's bytes.
        Data,
        /// The end: every connection's events end with one.
        Closed,
    }

    /// One event of the engine's, copied out of the host's.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub struct NetEvent {
        /// What it says.
        pub kind: EventKind,
        /// The game's number of the connection.
        pub conn: u32,
        /// How it went.
        pub result: NetResult,
        /// (opened, a fetch) the HTTP status.
        pub status: i32,
        /// (closed, a WebSocket) the close code, 1006 when not closed cleanly.
        pub code: i32,
        /// (data) a binary message.
        pub binary: bool,
        /// (opened) the URL after redirects.
        pub url: Option<String>,
        /// (opened, a fetch) `"name: value\n"` lines, names lower case.
        pub headers: Option<String>,
        /// (opened, a WebSocket) the protocol the server chose.
        pub protocol: Option<String>,
        /// (closed) the close reason, or what failed.
        pub reason: Option<String>,
        /// (data) the bytes.
        pub data: Vec<u8>,
    }

    /// What a poll found.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum Poll {
        /// An event.
        Event(NetEvent),
        /// Nothing now.
        None,
        /// The engine went: every connection with it, and no new link for 10 s.
        Gone,
    }

    /// Whether that kind can be had here.
    #[must_use]
    pub fn available(kind: Kind) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a plain query of the host's.
            unsafe { crate::ffi::hos_net_available(kind as c_int) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::net::available(kind)
        }
    }

    /// What mod number `no` (never 0) may reach: `true` sent, `false` no engine.
    #[must_use]
    pub fn grant(no: u32, g: &Grant) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            let id = crate::c_string(&g.id);
            let origins: Vec<std::ffi::CString> = g.origins.iter().map(|o| crate::c_string(o)).collect();
            let ipc: Vec<std::ffi::CString> = g.ipc.iter().map(|o| crate::c_string(o)).collect();
            let op: Vec<*const core::ffi::c_char> = origins.iter().map(|c| c.as_ptr()).collect();
            let ip: Vec<*const core::ffi::c_char> = ipc.iter().map(|c| c.as_ptr()).collect();
            let n = |v: &[*const core::ffi::c_char]| c_int::try_from(v.len()).unwrap_or(c_int::MAX);
            // SAFETY: every string is NUL-terminated and lives across the call, which copies them; the arrays hold
            // `n` pointers each.
            unsafe {
                crate::ffi::hos_net_grant(
                    no,
                    id.as_ptr(),
                    c_int::from(g.any),
                    c_int::from(g.lan),
                    op.as_ptr(),
                    n(&op),
                    ip.as_ptr(),
                    n(&ip),
                ) != 0
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::net::grant(no, g)
        }
    }

    /// A connection of mod number `no`, the game's number `conn` (never 0): `true` sent (an opened event answers),
    /// `false` no engine.
    #[must_use]
    pub fn open(no: u32, conn: u32, o: &Open) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            let url = crate::c_string(&o.url);
            let method = crate::c_string(&o.method);
            let headers = crate::c_string(&o.headers);
            let protocols = crate::c_string(&o.protocols);
            // SAFETY: NUL-terminated strings and a body of `len` bytes, all living across the call, which copies them.
            unsafe {
                crate::ffi::hos_net_open(
                    no,
                    conn,
                    o.kind as c_int,
                    url.as_ptr(),
                    method.as_ptr(),
                    headers.as_ptr(),
                    protocols.as_ptr(),
                    o.body.as_ptr(),
                    o.body.len(),
                    o.timeout_ms,
                ) != 0
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::net::open(no, conn, o)
        }
    }

    /// A message (or an IPC connection's bytes) sent, in order: `true`, `false` no engine.
    #[must_use]
    pub fn send(conn: u32, binary: bool, data: &[u8]) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: `data.len()` bytes that live across the call, which copies them.
            unsafe { crate::ffi::hos_net_send(conn, c_int::from(binary), data.as_ptr(), data.len()) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::net::send(conn, binary, data)
        }
    }

    /// A connection closed (a WebSocket's code and reason, at most 123 bytes): a closed event follows.
    pub fn close(conn: u32, code: i32, reason: &str) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            let reason = crate::c_string(reason);
            // SAFETY: a NUL-terminated reason, copied by the call.
            unsafe { crate::ffi::hos_net_close(conn, code, reason.as_ptr()) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::net::close(conn, code, reason)
        }
    }

    /// The next event, without waiting.
    #[must_use]
    pub fn poll() -> Poll {
        #[cfg(not(feature = "fake"))]
        {
            let mut ev = core::mem::MaybeUninit::<crate::ffi::HosNetEvent>::zeroed();
            // SAFETY: the host fills the event (it zeroes it first), whatever it answers.
            let r = unsafe { crate::ffi::hos_net_poll(ev.as_mut_ptr()) };
            match r {
                0 => Poll::None,
                r if r < 0 => Poll::Gone,
                _ => {
                    // SAFETY: filled by the host's poll, which answered 1.
                    let mut ev = unsafe { ev.assume_init() };
                    let out = copied(&ev);
                    // SAFETY: the event the host filled, given back once.
                    unsafe { crate::ffi::hos_net_event_free(&raw mut ev) };
                    Poll::Event(out)
                }
            }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::net::poll()
        }
    }

    /// The host's event copied out.
    #[cfg(not(feature = "fake"))]
    fn copied(ev: &crate::ffi::HosNetEvent) -> NetEvent {
        let data = if ev.data.is_null() || ev.len == 0 {
            Vec::new()
        } else {
            // SAFETY: the host's `len` bytes at `data`, alive until the event is freed.
            unsafe { core::slice::from_raw_parts(ev.data, ev.len) }.to_vec()
        };
        NetEvent {
            kind: match ev.kind {
                1 => EventKind::Opened,
                2 => EventKind::Data,
                _ => EventKind::Closed,
            },
            conn: ev.conn,
            result: NetResult::from_code(ev.result),
            status: ev.status,
            code: ev.code,
            binary: ev.binary != 0,
            url: crate::host_str(ev.url),
            headers: crate::host_str(ev.headers),
            protocol: crate::host_str(ev.protocol),
            reason: crate::host_str(ev.reason),
            data,
        }
    }
}

/// The run: switches set at the start, the game's quit, background threads (`host/game_host.h`).
pub mod run {
    /// An environment switch set for the rest of the run: the host's main thread at the start, before any other
    /// thread. `false` refused.
    #[must_use]
    pub fn switch_set(name: &str, value: &str) -> bool {
        #[cfg(not(feature = "fake"))]
        {
            let (n, v) = (crate::c_string(name), crate::c_string(value));
            // SAFETY: two NUL-terminated strings the host copies.
            unsafe { crate::ffi::hos_switch_set(n.as_ptr(), v.as_ptr()) != 0 }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::switch_set(name, value)
        }
    }

    /// The game quits with `code` (`hos_quit`): the close (the mods' stores written) and the exit, on a thread of the
    /// host's; this returns at once and the game runs on until the exit. Once: a later call does nothing. Under the
    /// stand-in host, the code is kept ([`crate::fake::quit_code`]).
    pub fn quit(code: i32) {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a plain call; the host keeps the code and starts its own thread.
            unsafe { crate::ffi::hos_quit(code) }
        }
        #[cfg(feature = "fake")]
        {
            crate::fake::set_quit(code);
        }
    }

    /// The calling thread runs below the game's priority.
    pub fn thread_background() {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a plain call on the calling thread.
            unsafe { crate::ffi::hos_thread_background() }
        }
    }
}

/// The mods folder's and `profile.json`'s change notices (`host/mod_watch.c`, re-exported by `game_host.h`), for hot
/// reload: what the game side's watch thread (`api::watch`) waits in, and the walks it makes where no notice comes.
///
/// The stand-in host (feature `fake`) has no notices: [`ModWatch::open`] gives `None`, and the walks' numbers are 0.
pub mod watch {
    use std::path::Path;

    /// The most folders watched one by one by default (Linux), past which the mods folder is walked instead.
    pub const MAX_DIRS: i32 = 8192;

    /// One notice.
    #[derive(Debug, Clone, PartialEq, Eq)]
    pub enum Notice {
        /// Something under the mods folder changed: its path under it, `/` between names (`""`: the folder itself).
        Root(String),
        /// The list file changed (made, written, moved over, deleted).
        List,
        /// Notices were lost: everything is to be looked at again, once.
        Overflow,
    }

    /// What a watch has (`ModWatchStats`).
    #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
    pub struct Stats {
        /// The mods folder is watched by notices (else it is walked).
        pub root_notify: bool,
        /// The list's folder is.
        pub list_notify: bool,
        /// Folders the system watches for us.
        pub dirs: i32,
        /// Times notices were lost.
        pub overflows: i32,
        /// Notices read.
        pub notices: i64,
        /// Returns from the system's wait.
        pub wakeups: i64,
        /// The memory the watch holds.
        pub bytes: usize,
    }

    /// An open watch of the mods folder and the list. [`ModWatch::wait`] and [`ModWatch::stats`] are one thread's at a
    /// time (a lock keeps them so); [`ModWatch::wake`] is any thread's. Closed when dropped.
    pub struct ModWatch {
        #[cfg(not(feature = "fake"))]
        raw: core::ptr::NonNull<crate::ffi::ModWatch>,
        #[cfg(not(feature = "fake"))]
        waiting: std::sync::Mutex<()>,
    }

    // SAFETY: the host's watch is made for one waiting thread and wakes from any: `mod_watch_wait` and
    // `mod_watch_stats` are called under `waiting` (one thread at a time), `mod_watch_wake` writes an eventfd or sets
    // an event, which any thread may do, and `mod_watch_close` runs once, at the drop, when no other reference is left.
    #[cfg(not(feature = "fake"))]
    unsafe impl Send for ModWatch {}
    // SAFETY: as for Send.
    #[cfg(not(feature = "fake"))]
    unsafe impl Sync for ModWatch {}

    #[cfg(not(feature = "fake"))]
    fn c_path(p: &Path) -> std::ffi::CString {
        crate::c_string(&p.to_string_lossy())
    }

    #[cfg(not(feature = "fake"))]
    unsafe extern "C" fn told(user: *mut core::ffi::c_void, what: core::ffi::c_int, rel: *const core::ffi::c_char) {
        // SAFETY: `user` is the `&mut &mut dyn FnMut` that `wait` passed, alive and not otherwise borrowed for the
        // whole wait, which is the only time the host calls this.
        let f = unsafe { &mut *user.cast::<&mut dyn FnMut(Notice)>() };
        let n = match what {
            crate::ffi::MOD_WATCH_LIST => Notice::List,
            crate::ffi::MOD_WATCH_OVERFLOW => Notice::Overflow,
            _ => Notice::Root(crate::host_str(rel).unwrap_or_default()),
        };
        f(n);
    }

    impl ModWatch {
        /// Watches `root` (the mods folder) and `list` (`profile.json`), each by the system's notices where it can be
        /// (else [`Stats`] says so, and the caller walks it): `None` only when out of memory, or in the stand-in host.
        /// `max_dirs`: the most folders watched one by one ([`MAX_DIRS`]); `force_poll`: no notices at all.
        #[must_use]
        pub fn open(root: &Path, list: Option<&Path>, max_dirs: i32, force_poll: bool) -> Option<ModWatch> {
            #[cfg(not(feature = "fake"))]
            {
                let root = c_path(root);
                let list = list.map(c_path);
                // SAFETY: NUL-terminated strings, copied by the host before it returns.
                let raw = unsafe {
                    crate::ffi::mod_watch_open(
                        root.as_ptr(),
                        list.as_ref().map_or(core::ptr::null(), |l| l.as_ptr()),
                        max_dirs,
                        i32::from(force_poll),
                    )
                };
                core::ptr::NonNull::new(raw).map(|raw| ModWatch { raw, waiting: std::sync::Mutex::new(()) })
            }
            #[cfg(feature = "fake")]
            {
                let _ = (root, list, max_dirs, force_poll);
                None
            }
        }

        /// Waits up to `timeout_ms` (-1: until a notice or a [`ModWatch::wake`]) and hands each notice to `f`, on this
        /// thread: how many were handed (0: the time ran out, or a wake).
        pub fn wait(&self, timeout_ms: i32, f: &mut dyn FnMut(Notice)) -> i32 {
            #[cfg(not(feature = "fake"))]
            {
                let _one = self.waiting.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
                let mut f = f;
                // SAFETY: the watch is open (closed only at the drop); `user` points at `f`, which outlives the call,
                // and `told` is the only reader of it, on this thread, during the call.
                unsafe { crate::ffi::mod_watch_wait(self.raw.as_ptr(), timeout_ms, told, (&raw mut f).cast()) }
            }
            #[cfg(feature = "fake")]
            {
                let _ = (timeout_ms, f);
                0
            }
        }

        /// The wait that runs (or the next) returns at once. Any thread.
        pub fn wake(&self) {
            #[cfg(not(feature = "fake"))]
            // SAFETY: the watch is open; a wake is any thread's.
            unsafe {
                crate::ffi::mod_watch_wake(self.raw.as_ptr());
            }
        }

        /// What the watch has now. Waits for a wait that runs on another thread: the waiting thread's, between its
        /// waits.
        #[must_use]
        pub fn stats(&self) -> Stats {
            #[cfg(not(feature = "fake"))]
            {
                let _one = self.waiting.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
                let mut raw = crate::ffi::ModWatchStats::default();
                // SAFETY: the watch is open; raw is a local the host writes whole.
                unsafe { crate::ffi::mod_watch_stats(self.raw.as_ptr(), &raw mut raw) };
                Stats {
                    root_notify: raw.root_notify != 0,
                    list_notify: raw.list_notify != 0,
                    dirs: raw.dirs,
                    overflows: raw.overflows,
                    notices: raw.notices,
                    wakeups: raw.wakeups,
                    bytes: raw.bytes,
                }
            }
            #[cfg(feature = "fake")]
            {
                Stats::default()
            }
        }
    }

    #[cfg(not(feature = "fake"))]
    impl Drop for ModWatch {
        fn drop(&mut self) {
            // SAFETY: the last reference: no wait runs (it would hold a borrow), and the host frees it once.
            unsafe { crate::ffi::mod_watch_close(self.raw.as_ptr()) };
        }
    }

    /// A folder's files as one number (each file's path under it, size and time of writing): not `.` names or
    /// `node_modules`, and with `entry_top`, not `src` or `test` at the top unless it is `entry_top` (a script mod's:
    /// the game loads what is built). At most `limit` files, 12 folders deep, never through a link. 0 in the stand-in.
    #[must_use]
    pub fn hash(dir: &Path, entry_top: Option<&str>, limit: usize) -> u64 {
        #[cfg(not(feature = "fake"))]
        {
            let dir = c_path(dir);
            let top = entry_top.map(crate::c_string);
            let limit = i32::try_from(limit).unwrap_or(i32::MAX);
            // SAFETY: NUL-terminated strings, read during the call only.
            unsafe {
                crate::ffi::mod_watch_hash(dir.as_ptr(), top.as_ref().map_or(core::ptr::null(), |t| t.as_ptr()), limit)
            }
        }
        #[cfg(feature = "fake")]
        {
            let _ = (dir, entry_top, limit);
            0
        }
    }

    /// A file's size and time of writing as one number, 0 when it is not there (and in the stand-in).
    #[must_use]
    pub fn file_sig(path: &Path) -> u64 {
        #[cfg(not(feature = "fake"))]
        {
            let path = c_path(path);
            // SAFETY: a NUL-terminated string, read during the call only.
            unsafe { crate::ffi::mod_watch_file_sig(path.as_ptr()) }
        }
        #[cfg(feature = "fake")]
        {
            let _ = path;
            0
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

    /// The entry the prompts' font needs in a size table whose entry for the game's font is `entry`: `entry` when
    /// that fits, 0 when no prompts' font is served. The stand-in host's: `entry`.
    #[must_use]
    pub fn font_entry(entry: u32) -> u32 {
        #[cfg(not(feature = "fake"))]
        {
            // SAFETY: a value call; the host reads its own files.
            unsafe { crate::ffi::hos_prompts_font_entry(entry) }
        }
        #[cfg(feature = "fake")]
        {
            entry
        }
    }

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
