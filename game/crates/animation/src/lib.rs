//! `HOS_NATIVE_ANIMATION`: the game's skeletal animation maths (NintendoWare g3d's, under every animated model) on host
//! code, bit for bit. On by default; `HOS_NATIVE_ANIMATION=0` runs all of it lifted.
//!
//! The pieces (the kernels are `kernels/anim_*.c`, each written from a behavioural spec:
//! docs/dev/reference/native-animation/):
//!
//! | piece | routine | what | hook |
//! |---|---|---|---|
//! | blend | `f_814f6c60` | one bone's animation result added, weighted, into its blended record (rotation as three angles) | unwired ([`rotations`]) |
//! | blend quat | `f_814f7080` | the same, the rotation a quaternion or three angles | unwired ([`rotations`]) |
//! | rotation rows | `f_814f5430` | one bone's rotation as the three rows of its local matrix | entry, can return ([`rotations`]) |
//! | curves | `f_814f0620` | one bone's animation curves at a frame: each value, each curve's cache record | unwired ([`curves`]) |
//! | palette | the two loops of `f_81500200` | a model's skinning matrix palette | a jump over the loops ([`palette`]) |
//! | world | `f_81501180` | the bones' world matrices from their parents | unwired ([`world`]) |
//! | bones | `f_814f9460` | the bones' blended records to their local matrices | entry, can return ([`bones`]) |
//!
//! What a hook hands back: what is read after it, and nothing else. A whole function: the memory it writes and its
//! return value (the rotation rows' 1 in x0; the others return nothing); everything else it leaves (its scratch
//! registers, the flags) is dead at its return: no caller reads one before writing it (docs/dev/reference/
//! native-animation/README.md says how that was found, routine by routine). The palette's loops: the palette, and x10,
//! the one register the rest of `f_81500200` reads of what the loops leave.
//!
//! Each wired hook is a hook site (docs/dev/reference/hooks.md): the `animation.*` rows of `game/sites/sites.toml`. The
//! callbacks are engine callbacks ([`callbacks`], installed at start by `game_core::engine`); `animation.paletteEnd`, at
//! the loops' way out, gets its own only in check mode.
//!
//! A wired piece answers only where its code is the game's own: no ExeFS patch of the build writes a byte of its
//! routine or of the routines its kernel computes in place of calling them (`native_hook::Stock`, asked on the piece's
//! first call; the spans are [`layout`]'s). Patched, or a build that says nothing of its patches: every call runs
//! lifted, counted with the reason.
//!
//! - `HOS_NATIVE_ANIMATION=0`: no callback is installed: every call runs lifted, as without this.
//! - unset or `1`: a call on the host when its kernel can give the game's bits, else lifted. `HOS_AB` may flip it to
//!   lifted within a run ([`ab_off`]).
//! - `check`: the kernel's answer kept aside, the lifted code run for real, and both compared: a whole function at its
//!   return (every byte of every destination the routine may write, found from its arguments, against the kernel's
//!   answer laid over the entry bytes; x0 where the routine sets or keeps it, the callee-saved registers, FPSR), the
//!   palette's loops at their way out (the palette, x10, the registers that live through them, FPCR, FPSR). The lifted
//!   result is the one kept. Slow: for a look in the game.
//!
//! The float status, as the cloth's ([`gate_open`], [`FPSR_IN`]): the kernels run behind the float-mode gate (FPCR at
//! its default but FZ), FZ as the guest thread has it (the world and bone kernels take it; the others' specs decline
//! every call whose bits it could change). The lift raises none of FPSR's cumulative flags, so a kernel is told every
//! one of them is set already and reports none; FPSR is left as it was, and check mode compares it against the lifted
//! code's (both left as they were). Each kernel runs inside `native_hook::fp::at_default`: MXCSR at its default word,
//! the one its offline proof entered it at, whatever the game thread's (FTZ and DAZ under FZ since #2235).
//!
//! The log: an `animation` line at most every 10 s while calls come, and at the close with an `animation declines`
//! line a piece ([`stats`]); in check mode the first mismatch's detail.
#![allow(unsafe_code)]

mod bones;
mod curves;
mod ffi;
mod layout;
mod palette;
mod rotations;
mod stats;
mod whole;
mod world;

use core::sync::atomic::{AtomicU8, Ordering::Relaxed};

use game_sites::{SiteCx, SiteFn, SiteId};
use host_sys::ctx::Ctx;

/// How the animation runs (`HOS_NATIVE_ANIMATION`).
pub use native_hook::Mode;

/// The switch.
const SWITCH: &str = "HOS_NATIVE_ANIMATION";

/// `HOS_NATIVE_ANIMATION` as read (bit 7: its start line not yet logged; 0xff: not read).
static MODE: AtomicU8 = AtomicU8::new(0xff);
const UNLOGGED: u8 = 0x80;

/// Whether check mode's compare at the palette loops' way out has no site in this build (said in the start line).
static END_MISSING: AtomicU8 = AtomicU8::new(0);

fn read_mode() -> Mode {
    native_hook::read_mode(SWITCH)
}

fn mode_bits() -> u8 {
    let m = MODE.load(Relaxed);
    if m != 0xff {
        return m;
    }
    let read = read_mode() as u8 | UNLOGGED;
    match MODE.compare_exchange(0xff, read, Relaxed, Relaxed) {
        Ok(_) => read,
        Err(now) => now,
    }
}

fn mode_of(bits: u8) -> Mode {
    match bits & !UNLOGGED {
        0 => Mode::Off,
        1 => Mode::On,
        _ => Mode::Check,
    }
}

/// `HOS_NATIVE_ANIMATION`, read once.
#[must_use]
pub fn mode() -> Mode {
    mode_of(mode_bits())
}

/// The mode at a hook's call: the first call says it in the log (the start line; the callbacks are installed before
/// the log is open).
fn mode_at_call() -> Mode {
    let m = mode_bits();
    if m & UNLOGGED != 0 && MODE.compare_exchange(m, m & !UNLOGGED, Relaxed, Relaxed).is_ok() {
        let mode = mode_of(m);
        if mode != Mode::Off {
            host_sys::log::info(&format!(
                "animation: the skeletal animation maths on the host ({SWITCH}{})",
                if mode == Mode::Check {
                    "=check: each call compared with the lifted code, which is kept"
                } else {
                    ", on by default; =0 runs it lifted"
                }
            ));
            if mode == Mode::Check && END_MISSING.load(Relaxed) != 0 {
                host_sys::log::info(
                    "animation: this build places no animation.paletteEnd: the palette loops' answers are not compared",
                );
            }
        }
    }
    mode_of(m)
}

/// The animation's engine callbacks, by site: none with `HOS_NATIVE_ANIMATION=0`, and none in a game build other than
/// the one whose addresses `layout.rs` names (the site rows may find these routines in another build; the hooks'
/// table cells, evaluators and entries are e0f3ccfa's); the palette loops' way out (check mode's compare) only in check
/// mode. Called once at start (`game_core::engine::install`).
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    let m = mode();
    let mut v = Vec::new();
    if m == Mode::Off {
        return v;
    }
    if host_sys::info::build_id() != layout::BUILD {
        host_sys::log::info(&format!(
            "animation: this game build is not the one the hooks' addresses are of ({}): no animation hook installed",
            &layout::BUILD[..8]
        ));
        return v;
    }
    v.extend_from_slice(ENGINE);
    if m == Mode::Check {
        END_MISSING.store(u8::from(!end_placed()), Relaxed);
        v.push(("animation.paletteEnd", palette::on_palette_end as SiteFn));
    }
    v
}

/// Whether this build's lift placed check mode's compare at the palette loops' way out (the build's site table, not
/// the row's presence in the host's).
fn end_placed() -> bool {
    SiteId::by_name("animation.paletteEnd").is_some()
        && game_sites::placed_in_build("animation.paletteEnd") == Some(true)
}

/// The pieces that beat the lift. Unwired, slower than `main` @ `fe0f4577d`'s lift (#2235) in the offline bench, their
/// kernels and hooks kept and tested: the two blends, the curves, the world matrices.
const ENGINE: &[(&str, SiteFn)] = &[
    ("animation.rotRows", rotations::on_rot_rows),
    ("animation.palette", palette::on_palette),
    ("animation.bones", bones::on_bones),
];

/// At the close (the game's shutdown): the run's counts, and a line a piece with the reasons calls ran lifted.
pub fn end() {
    if mode() != Mode::Off {
        stats::end();
    }
}

/// `HOS_AB`'s side that runs the switch off (`HOS_AB=HOS_NATIVE_ANIMATION=0`): this call runs lifted. Asked once a
/// call, on the plain path only (check mode is not measured): each call is answered alone, nothing kept between two,
/// so a flip between any two calls is safe. One relaxed load when no A/B runs.
fn ab_off() -> bool {
    host_sys::paths::ab_value(c"HOS_NATIVE_ANIMATION", 1) == 0
}

/// The kernels' float-mode gate. The lift computes the game's floats by the host's model
/// (builder/crates/sem/src/fp.rs): FPCR.FZ and DN are read, NaNs are the Arm's, and none of FPSR's cumulative flags
/// (IOC, DZC, OFC, UFC, IXC, IDC) is raised. A kernel is written for FPCR at its default but FZ (round to nearest, no
/// DN, AHP, FZ16, trap enables or FEAT_AFP bits): that is the gate, whatever FPSR holds. The lifted code raises no
/// cumulative flag, so the host raises none either: each kernel is taken to start with every one of them set already
/// ([`FPSR_IN`], so it has none to add: the kernels' interfaces have no status result), and FPSR is left as it was.
pub(crate) fn gate_open(fpcr: u64) -> bool {
    fpcr & native_hook::regs::FPCR_NOT_PLAIN == 0
}

/// FPCR.FZ as the kernels take it (1 on, 0 off).
pub(crate) fn fz(fpcr: u64) -> core::ffi::c_int {
    ((fpcr >> 24) & 1) as core::ffi::c_int
}

/// The float status a kernel is told is set already: IOC, DZC, OFC, UFC, IXC, IDC. (The kernels' interfaces say so
/// themselves: they report no status, and the guest's is left as it was; the specs' "inexact already set" is this.)
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const FPSR_IN: u32 = native_hook::regs::FPSR_FLAGS;

/// The kernels' resolver of the ranges a routine reads: the host pointer of `[a, a + n)` by the host's range check
/// alone, or null.
/// The resolver refuses any range meeting the running routine's own stack frame ([`FRAME`]).
extern "C" fn range(a: u64, n: u64) -> *mut core::ffi::c_void {
    guest(a, n).map_or(core::ptr::null_mut(), <*mut u8>::cast)
}

thread_local! {
    /// The stack the running whole function (and what it calls) uses below the stack pointer at its entry, as
    /// `(start, bytes)`: the routine writes its frame there before it reads its inputs, so an input or an output in
    /// it is declined (none in a call with no frame: `(0, 0)`).
    static FRAME: core::cell::Cell<(u64, u64)> = const { core::cell::Cell::new((0, 0)) };
}

/// The routine's stack frame for the hook's call: below `sp`, `bytes` of it (0: none).
pub(crate) fn set_frame(sp: u64, bytes: u64) {
    FRAME.set((sp.wrapping_sub(bytes), bytes));
}

/// The host pointer of guest bytes `[a, a + n)` by the host's range check, or `None`; `None` too when they meet the
/// running whole function's own stack frame.
pub(crate) fn guest(a: u64, n: u64) -> Option<*mut u8> {
    if in_frame(a, n) { None } else { native_hook::mem::host(a, n) }
}

fn in_frame(a: u64, n: u64) -> bool {
    let (lo, len) = FRAME.get();
    len != 0 && native_hook::mem::overlaps(a, n, lo, len)
}

/// Hook-owned reads stage their bytes before any guest write. The C kernel ABI takes
/// resolved guest spans for its own loads.
fn read(a: u64, dst: &mut [u8]) -> bool {
    !in_frame(a, dst.len() as u64) && native_hook::mem::hook_read(a, dst)
}

/// The bone kernel's read resolver: [`range`], read-only.
extern "C" fn range_const(a: u64, n: u64) -> *const core::ffi::c_void {
    range(a, n).cast_const()
}

/// Whether any byte of `[a, a + n)` lies in the game's loaded image (every module the host reports: rtld, main, the
/// subsdks, the sdk; their code and data, which these routines never write), or in the main module.
fn in_image(a: u64, n: u64) -> bool {
    let (base, end) = host_sys::info::image_span();
    let main = host_sys::info::main_image();
    (end > base && native_hook::mem::overlaps(a, n, base, end - base))
        || (main.size != 0 && native_hook::mem::overlaps(a, n, main.base, main.size))
}

/// The resolver of the ranges a routine writes: as [`range`], and null when any byte lies in the game's loaded image.
/// The same on the plain path and in check mode.
extern "C" fn store(a: u64, n: u64) -> *mut core::ffi::c_void {
    if in_image(a, n) {
        return core::ptr::null_mut();
    }
    range(a, n)
}

/// The bone kernel's store check: 1 when [`store`] gives the range.
extern "C" fn store_ok(a: u64, n: u64) -> core::ffi::c_int {
    core::ffi::c_int::from(!store(a, n).is_null())
}

/// The context of the running hook.
fn ctx(cx: &mut SiteCx<'_, '_>) -> *mut Ctx {
    native_hook::regs::ctx(cx)
}

/// Serialises the tests that use the crate's shared state (the mode, the totals).
#[cfg(test)]
static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

/// A test's start: the stand-in host empty, the mode `m`, the totals at zero, nothing pending, the real kernels. Hold
/// the guard for the test.
#[cfg(test)]
pub(crate) fn test_start(m: Mode) -> std::sync::MutexGuard<'static, ()> {
    let g = TEST_LOCK.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    host_sys::fake::reset();
    host_sys::fake::set_build("test", layout::BUILD);
    // (a build whose patches write nothing: every piece's code the game's own, asked again)
    host_sys::info::set_exefs_writes(Some(Vec::new()));
    for code in layout::CODE {
        code.forget();
    }
    MODE.store(m as u8, Relaxed);
    stats::reset();
    palette::PENDING.set(None);
    rotations::KERNELS.set(rotations::Kernels::REAL);
    curves::KERNEL.set(curves::real_kernel);
    palette::KERNEL.set(palette::real_kernel);
    world::KERNEL.set(world::real_kernel);
    bones::KERNEL.set(bones::real_kernel);
    g
}

#[cfg(test)]
mod tests;
