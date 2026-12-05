//! `HOS_NATIVE_FX`: three routines of the game's effect and sound code on host code, bit for bit. On by default;
//! `HOS_NATIVE_FX=0` runs all of them lifted.
//!
//! The pieces (the kernels are `kernels/*.c`, written from behavioural specs: docs/dev/reference/native-fx/):
//!
//! | piece | routine | what | hook |
//! |---|---|---|---|
//! | reverb | `f_8372a5a0` (with its sample helper `f_8372af30`) | the audio engine's reverb over a buffer of two, four or six channels, in place, its delay lines and filters carried on | entry, can return ([`reverb`]) |
//! | emitter axes | `f_8012ba70` | an effect's matrix split into unit axes and lengths, stored in the effect link | entry, can return ([`triggers`]) |
//! | angle fraction | `f_806fe5f0` | a sound's angle against an axis of the listener's frame as a fraction between two limits (a cone's volume factor) | entry, can return ([`triggers`]) |
//!
//! What a hook hands back: what a caller can see, and nothing else: the memory the routine writes, its return value
//! (the angle fraction's float in v0; the other two return nothing) and the callee-saved registers, which it leaves as
//! they were. Everything else the routines leave (their scratch registers, the flags, the bytes of their own frames
//! below the stack pointer) is dead at their return: no caller reads it before writing it
//! (docs/dev/reference/native-fx/README.md).
//!
//! Each hook is a hook site (docs/dev/reference/hooks.md): the `fx.*` rows of `game/sites/sites.toml`. The callbacks
//! are engine callbacks ([`callbacks`], installed at start by `game_core::engine`). Each piece stands alone: its own
//! kernel file (the two trigger routines share `fxt_kernels.c`), its own module and its own row in [`ENGINE`], so one
//! can be left out without touching the others.
//!
//! - `HOS_NATIVE_FX=0`: no callback is installed: every call runs lifted, as without this.
//! - unset or `1`: a call on the host when its kernel can give the game's bits, else lifted. `HOS_AB` may flip it to
//!   lifted within a run ([`ab_off`]).
//! - `check`: the kernel's answer kept aside, the lifted routine run for real from the hook, and both compared at its
//!   return: every byte of every region the routine may write (found from its arguments, never from the kernel's
//!   answer), the return value, the callee-saved registers, FPCR and FPSR. The lifted result is the one kept. Slow:
//!   for a look in the game.
//!
//! The float status, as the cloth's ([`gate_open`]): the kernels run with flush to zero as the guest thread has it
//! (FPCR.FZ), behind the float-mode gate (FPCR at its default but FZ). The lift raises none of FPSR's cumulative
//! flags, so a kernel is told every one of them is set already ([`ffi::FLAGS_SET`]), nothing it reports goes into
//! FPSR, and FPSR is left as it was; check mode compares it against the lifted code's (both left as they were).
//!
//! The log: an `fx` line at most every 10 s while calls come, and at the close with an `fx declines` line a piece
//! ([`stats`]); in check mode the first mismatch's detail.
#![allow(unsafe_code)]

mod ffi;
mod layout;
mod reverb;
mod stats;
mod triggers;

use core::sync::atomic::{AtomicU8, Ordering::Relaxed};

use game_sites::{SiteCx, SiteFn};
use host_sys::ctx::Ctx;

/// How the effect area runs (`HOS_NATIVE_FX`).
pub use native_hook::Mode;

/// The switch.
const SWITCH: &str = "HOS_NATIVE_FX";

/// `HOS_NATIVE_FX` as read (bit 7: its start line not yet logged; 0xff: not read).
static MODE: AtomicU8 = AtomicU8::new(0xff);
const UNLOGGED: u8 = 0x80;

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

/// `HOS_NATIVE_FX`, read once.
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
                "fx: the reverb, the emitter axes and the angle fraction on the host ({SWITCH}{})",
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

/// The effect area's engine callbacks, by site: none with `HOS_NATIVE_FX=0`, and none for a game build other than the
/// one `layout.rs` names. Called once at start
/// (`game_core::engine::install`).
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    // (the hooks name this build's addresses (layout.rs): for another build, none; its sites, found by their
    // signatures there, run lifted)
    if mode() == Mode::Off || host_sys::info::build_id() != layout::BUILD {
        return Vec::new();
    }
    ENGINE.to_vec()
}

/// The hooks, one a piece (a piece left out: its row here and its site's rows in `game/sites/sites.toml`).
const ENGINE: &[(&str, SiteFn)] = &[
    ("fx.reverb", reverb::on_reverb),
    ("fx.emitterAxes", triggers::on_emitter_axes),
    ("fx.angle", triggers::on_angle),
];

/// At the close (the game's shutdown): the run's counts, and a line a piece with the reasons calls ran lifted.
pub fn end() {
    if mode() != Mode::Off {
        stats::end();
    }
}

/// `HOS_AB`'s side that runs the switch off (`HOS_AB=HOS_NATIVE_FX=0`): this call runs lifted. Asked once a call, on
/// the plain path only (check mode is not measured): each call is answered alone and leaves the routine's exact
/// bytes, nothing kept between two, so a flip between any two calls is safe. One relaxed load when no A/B runs.
fn ab_off() -> bool {
    host_sys::paths::ab_value(c"HOS_NATIVE_FX", 1) == 0
}

/// The kernels' float-mode gate. The lift computes the game's floats by the host's model
/// (builder/crates/sem/src/fp.rs): FPCR.FZ and DN are read, NaNs are the Arm's, and none of FPSR's cumulative flags
/// (IOC, DZC, OFC, UFC, IXC, IDC) is raised. A kernel is written for FPCR at its default but FZ (round to nearest, no
/// DN, AHP, FZ16, trap enables or FEAT_AFP bits): that is the gate, whatever FPSR holds. The lifted code raises no
/// cumulative flag, so the host raises none either: each kernel is taken to start with every one of them set already
/// ([`ffi::FLAGS_SET`]: the reverb's is told so; the trigger kernels' report of what they raise is not used), and FPSR
/// is left as it was.
pub(crate) fn gate_open(fpcr: u64) -> bool {
    fpcr & native_hook::regs::FPCR_NOT_PLAIN == 0
}

/// FPCR.FZ as the kernels take it: 0 or 1.
pub(crate) fn fz(fpcr: u64) -> u32 {
    ((fpcr >> 24) & 1) as u32
}

/// Whether a range a call writes may be written by the host: in the guest window, and no byte of it in the game's
/// loaded image (every module the host reports: rtld, main, the subsdks, the sdk; their code and data, which none of
/// these routines writes). The same on the plain path and in check mode.
pub(crate) fn writable(a: u64, n: u64) -> bool {
    let (base, end) = host_sys::info::image_span();
    let main = host_sys::info::main_image();
    !((end > base && native_hook::mem::overlaps(a, n, base, end - base))
        || (main.size != 0 && native_hook::mem::overlaps(a, n, main.base, main.size)))
}

/// The context of the running hook.
fn ctx(cx: &mut SiteCx<'_, '_>) -> *mut Ctx {
    native_hook::regs::ctx(cx)
}

/// Serialises the tests that use the crate's shared state (the mode, the totals).
#[cfg(test)]
static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

/// A test's start: the stand-in host empty, the mode `m`, the totals at zero, the real kernels. Hold the guard for the
/// test.
#[cfg(test)]
pub(crate) fn test_start(m: Mode) -> std::sync::MutexGuard<'static, ()> {
    let g = TEST_LOCK.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    host_sys::fake::reset();
    host_sys::fake::set_build("test", layout::BUILD);
    MODE.store(m as u8, Relaxed);
    stats::reset();
    reverb::KERNEL.set(reverb::real_kernel);
    ffi::FAST.set(None);
    triggers::KERNELS.set(triggers::Kernels::REAL);
    g
}

#[cfg(test)]
mod tests;
