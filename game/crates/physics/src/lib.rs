//! `HOS_NATIVE_PHYSICS`: routines of the game's physics (Havok's narrow phase, solver and broadphase boxes) on host
//! code, bit for bit. On by default; `HOS_NATIVE_PHYSICS=0` runs all of them lifted. Seven are installed ([`ENGINE`]);
//! the support point is written and tested but not installed ([`UNWIRED`] says what it waits for).
//!
//! The pieces (the kernels are `kernels/physics_*.c`, each written from a behavioural spec:
//! docs/dev/reference/native-physics/), each a whole function hooked at its entry (an `entry` site that can return):
//!
//! | piece | routine | what | module |
//! |---|---|---|---|
//! | vertex box | `f_81746440` | a convex vertex set's box under a transform | [`vbox`] |
//! | world box | `f_81a040bc` (with `f_8170341c`) | an oriented box's world box, rounded outward | [`worldbox`] |
//! | body box | `f_817d9d80` | a body's box update at the solver's last substep, its stream records | [`bodybox`] |
//! | contact | `f_81779980` | a contact manifold's solver record and its cache rows | [`contact`] |
//! | EPA box | `f_8170a4e0` | the box of a set of points under a transform | [`epabox`] |
//! | support | `f_817472e0` | a small convex shape's support point along a direction | [`support`] |
//! | relative placement | `f_817036a0` | one transform expressed in another's frame | [`relxf`] |
//! | triangle | `f_80171a90` | a mesh face turned into a triangle shape | [`triangle`] |
//!
//! What a hook hands back: what a caller can see of the routine, and nothing else: the memory it writes, its return
//! value (the triangle set-up's shape address in x0; the others return nothing) and the callee-saved registers, which
//! the hook leaves as they were, as the routine does. Its scratch registers and the flags are dead at its return: no
//! caller reads one before writing it (docs/dev/reference/native-physics/README.md says how that was found, routine
//! by routine). The installed pieces leave nothing below the stack pointer that later code reads: four have no frame;
//! for the world box, the body box update and the contact set-up no reader of their frames' bytes was found.
//!
//! Each hook is a hook site (docs/dev/reference/hooks.md): the `physics.*` rows of `game/sites/sites.toml`. The
//! callbacks are engine callbacks ([`callbacks`], installed at start by `game_core::engine`).
//!
//! - `HOS_NATIVE_PHYSICS=0`: no callback is installed: every call runs lifted, as without this.
//! - unset or `1`: a call on the host when its kernel can give the game's bits, else lifted. `HOS_AB` may flip it to
//!   lifted within a run ([`ab_off`]).
//! - `check`: the kernel run on private copies of the memory ([`shadow`]), the lifted code run for real on memory the
//!   kernel never touched, and both compared at the routine's return (every byte of every destination the routine may
//!   write, found from its arguments; x0 where the routine sets it; the callee-saved registers; FPSR). The lifted
//!   result is the one kept. Slow: for a look in the game.
//!
//! The float status, as the cloth's ([`gate_open`], [`FPSR_IN`]): the kernels run behind the float-mode gate (FPCR at
//! its default but FZ), FZ as the guest thread has it. The lift raises none of FPSR's cumulative IEEE flags, so a
//! kernel is told every one of them is set already and reports none; FPSR is left as it was. The one flag the lift
//! keeps is QC (saturation), which the body box update can raise: its kernel reports it, and the hook ORs it in.
//!
//! The log: a `physics` line at most every 10 s while calls come, and at the close with a `physics declines` line a
//! piece ([`stats`]); in check mode the first mismatch's detail.
#![allow(unsafe_code)]

mod bodybox;
mod contact;
mod epabox;
mod ffi;
mod layout;
mod relxf;
mod shadow;
mod stats;
mod support;
mod triangle;
mod vbox;
mod whole;
mod worldbox;

use core::sync::atomic::{AtomicU8, Ordering::Relaxed};

use game_sites::{SiteCx, SiteFn};
use host_sys::ctx::Ctx;

/// How the physics pieces run (`HOS_NATIVE_PHYSICS`).
pub use native_hook::Mode;

/// The switch.
const SWITCH: &str = "HOS_NATIVE_PHYSICS";

/// `HOS_NATIVE_PHYSICS` as read (bit 7: its start line not yet logged; 0xff: not read).
static MODE: AtomicU8 = AtomicU8::new(0xff);
const UNLOGGED: u8 = 0x80;

fn mode_bits() -> u8 {
    let m = MODE.load(Relaxed);
    if m != 0xff {
        return m;
    }
    let read = native_hook::read_mode(SWITCH) as u8 | UNLOGGED;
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

/// `HOS_NATIVE_PHYSICS`, read once.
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
                "physics: eight physics routines on the host ({SWITCH}{})",
                if mode == Mode::Check {
                    "=check: each call compared with the lifted code, which is kept"
                } else {
                    ", on by default; =0 runs them lifted"
                }
            ));
        }
    }
    mode_of(m)
}

/// The physics' engine callbacks, by site: none with `HOS_NATIVE_PHYSICS=0`, and none in a game build other than the
/// one whose addresses `layout.rs` names (the site rows may find these routines in another build; the hooks' data
/// cells and routines are e0f3ccfa's). Called once at start (`game_core::engine::install`).
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    let mut v = Vec::new();
    if mode() == Mode::Off {
        return v;
    }
    if host_sys::info::build_id() != layout::BUILD {
        host_sys::log::info(&format!(
            "physics: this game build is not the one the hooks' addresses are of ({}): no physics hook installed",
            &layout::BUILD[..8]
        ));
        return v;
    }
    v.extend_from_slice(ENGINE);
    v
}

/// The hooks: one line a piece (a piece measured slower than the lift comes out by its line, its module, its kernel
/// in build.rs's list and its site).
const ENGINE: &[(&str, SiteFn)] = &[
    ("physics.vertexBox", vbox::on_vbox),
    ("physics.worldBox", worldbox::on_worldbox),
    ("physics.bodyBox", bodybox::on_bodybox),
    ("physics.contact", contact::on_contact),
    ("physics.epaBox", epabox::on_epabox),
    ("physics.relXf", relxf::on_relxf),
    ("physics.triangle", triangle::on_triangle),
];

/// The pieces whose hooks are written and tested but not installed, and why: their sites cost a flag's load and run
/// lifted. A piece moves to [`ENGINE`] when what it waits for is done.
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const UNWIRED: &[(&str, SiteFn, &str)] = &[(
    "physics.support",
    support::on_support,
    "its kit's check is being extended for ties of subnormal products under flush to zero",
)];

/// At the close (the game's shutdown): the run's counts, and a line a piece with the reasons calls ran lifted.
pub fn end() {
    if mode() != Mode::Off {
        stats::end();
    }
}

/// `HOS_AB`'s side that runs the switch off (`HOS_AB=HOS_NATIVE_PHYSICS=0`): this call runs lifted. Asked once a
/// call, on the plain path only (check mode is not measured): each call is answered alone, nothing kept between two,
/// so a flip between any two calls is safe. One relaxed load when no A/B runs.
fn ab_off() -> bool {
    host_sys::paths::ab_value(c"HOS_NATIVE_PHYSICS", 1) == 0
}

/// The kernels' float-mode gate. The lift computes the game's floats by the host's model
/// (builder/crates/sem/src/fp.rs): FPCR.FZ and DN are read, NaNs are the Arm's, and none of FPSR's cumulative IEEE
/// flags (IOC, DZC, OFC, UFC, IXC, IDC) is raised. A kernel is written for FPCR at its default but FZ (round to
/// nearest, no DN, AHP, FZ16, trap enables or FEAT_AFP bits): that is the gate, whatever FPSR holds. The lifted code
/// raises no cumulative IEEE flag, so the host raises none either: each kernel is told every one of them is set
/// already ([`FPSR_IN`], so it has none to add), and FPSR is left as it was but for QC (the body box update's).
pub(crate) fn gate_open(fpcr: u64) -> bool {
    fpcr & native_hook::regs::FPCR_NOT_PLAIN == 0
}

/// FPCR.FZ as the kernels take it (1 on, 0 off).
pub(crate) fn fz(fpcr: u64) -> u32 {
    ((fpcr >> 24) & 1) as u32
}

/// The float status a kernel is told is set already: IOC, DZC, OFC, UFC, IXC, IDC (the kits' `status_already_set`).
pub(crate) const FPSR_IN: u32 = native_hook::regs::FPSR_FLAGS;

thread_local! {
    /// The stack the running whole function and its callees use below the stack pointer at its entry, as
    /// `(start, bytes)`: the routine writes its frame there before it reads its inputs, so an input or an output in
    /// it is declined (none in a call with no frame: `(0, 0)`).
    static FRAME: core::cell::Cell<(u64, u64)> = const { core::cell::Cell::new((0, 0)) };
}

/// The routine's stack frame for the hook's call: below `sp`, `bytes` of it (0: none).
pub(crate) fn set_frame(sp: u64, bytes: u64) {
    FRAME.set((sp.wrapping_sub(bytes), bytes));
}

/// The host pointer of guest bytes `[a, a + n)` by the host's range check, or `None`; `None` too when they meet the
/// running routine's own stack frame. Every guest range the kernels and hooks read or write is resolved here.
///
/// In check mode, while a kernel runs, the ranges resolve into the call's private copies ([`shadow`]): the kernel never
/// touches the memory the lifted routine then runs on.
pub(crate) fn guest(a: u64, n: u64) -> Option<*mut u8> {
    let (lo, len) = FRAME.get();
    if len != 0 && native_hook::mem::overlaps(a, n, lo, len) {
        return None;
    }
    if shadow::active() {
        return shadow::resolve(a, n);
    }
    native_hook::mem::host(a, n)
}

/// The kernels' resolver of the ranges a routine reads (and, for the kernels given one resolver, writes: the hook
/// accepted its outputs first, [`in_image`]): the host pointer of `[a, a + n)`, or null.
extern "C" fn range(a: u64, n: u64) -> *mut core::ffi::c_void {
    guest(a, n).map_or(core::ptr::null_mut(), <*mut u8>::cast)
}

/// Whether any byte of `[a, a + n)` lies in the game's loaded image (every module the host reports: rtld, main, the
/// subsdks, the sdk; their code and data, which these routines never write), or in the main module.
pub(crate) fn in_image(a: u64, n: u64) -> bool {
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

/// The context of the running hook.
fn ctx(cx: &mut SiteCx<'_, '_>) -> *mut Ctx {
    native_hook::regs::ctx(cx)
}

/// A guest value the hook reads for a kernel (a cell, a stack argument, a field), by a copy that never faults; `None`
/// when it cannot be read (or meets the running routine's frame).
/// In check mode while a kernel runs, it reads the call's private copies, as the kernel does.
pub(crate) fn peek<const N: usize>(a: u64) -> Option<[u8; N]> {
    let mut b = [0u8; N];
    let (lo, len) = FRAME.get();
    if len != 0 && native_hook::mem::overlaps(a, N as u64, lo, len) {
        return None;
    }
    if shadow::active() {
        let p = shadow::resolve(a, N as u64)?;
        // SAFETY: the host pointer of N bytes of the call's copies.
        unsafe { core::ptr::copy_nonoverlapping(p, b.as_mut_ptr(), N) };
        return Some(b);
    }
    host_sys::mem::copy_out(a, &mut b).then_some(b)
}

/// A guest u64, as [`peek`].
pub(crate) fn peek64(a: u64) -> Option<u64> {
    peek::<8>(a).map(u64::from_le_bytes)
}

/// A guest u32, as [`peek`].
pub(crate) fn peek32(a: u64) -> Option<u32> {
    peek::<4>(a).map(u32::from_le_bytes)
}

/// Serialises the tests that use the crate's shared state (the mode, the totals).
#[cfg(test)]
static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

/// A test's start: the stand-in host empty, the mode `m`, the totals at zero, the real kernels. Hold the guard for
/// the test.
#[cfg(test)]
pub(crate) fn test_start(m: Mode) -> std::sync::MutexGuard<'static, ()> {
    let g = TEST_LOCK.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    host_sys::fake::reset();
    host_sys::fake::set_build("test", layout::BUILD);
    MODE.store(m as u8, Relaxed);
    stats::reset();
    whole::FAULT.set(None);
    shadow::reset();
    g
}

#[cfg(test)]
mod tests;
