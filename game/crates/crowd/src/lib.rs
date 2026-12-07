//! `HOS_NATIVE_CROWD`: the game's Havok AI collision avoidance (the townspeople steering round obstacles and each other)
//! on host code, bit for bit, where it is faster than the lift. On by default; `HOS_NATIVE_CROWD=0` runs it all lifted.
//!
//! The pieces (the kernels are `kernels/crowd_kernels.c`, written from a behavioural spec:
//! docs/dev/reference/native-crowd/):
//!
//! | piece | routine | what | hook |
//! |---|---|---|---|
//! | capsule | `f_820e2520` | one capsule obstacle's time to impact for each of the 128 candidate velocities (the score table), and the push out of it when the character is inside | slower (191.65 against 155.54 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired: no site, no callback; its entry hook ([`whole`]) kept for the crate's tests |
//! | agent | `f_820e1d60` | one neighbour's time to collision for each candidate (the score table) and a penalty per candidate (the penalty table), or the push out when the two overlap | slower (379.05 against 219.56 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired: no site, no callback; its entry hook ([`whole`]) kept for the crate's tests |
//! | choose | the loop of `f_820e3140` | the 128 candidates scored, the best score of each lane kept with its group's index | a jump at the loop's set-up to its way out ([`choose`]) |
//!
//! What a hook hands back: what is read after it, and nothing else. A whole function (the unwired hooks): the memory it
//! writes and its return value (x0); everything else it leaves (its scratch registers, the flags) is dead at its return
//! (its one caller writes them before it reads them). The loop: the best scores (v21) and their indices (v28), the two
//! registers the rest of `f_820e3140` reads (the loop writes no memory, and every other register it leaves is written
//! again before it is read, or restored at the routine's return).
//!
//! The wired hook is a hook site (docs/dev/reference/hooks.md): the `crowd.*` rows of `game/sites/sites.toml`. The
//! callbacks are engine callbacks ([`callbacks`], installed at start by `game_core::engine`); `crowd.chooseEnd`, at the
//! loop's way out, gets its own only in check mode.
//!
//! - `HOS_NATIVE_CROWD=0`: no callback is installed: every call runs lifted, as without this.
//! - unset or `1`: a call on the host when its kernel can give the game's bits, else lifted. `HOS_AB` may flip it to
//!   lifted within a run ([`ab_off`]).
//! - `check`: the kernel's answer kept aside, the lifted code run for real, and both compared: a whole function at its
//!   return (every byte of every destination the routine may write, found from its arguments whatever the call's
//!   path, against the kernel's answer laid over the entry bytes, but the routine's own dead frame where the answer
//!   writes nothing; x0, the callee-saved registers, FPSR), the loop at its way out (v21, v28, the registers that live
//!   through it, FPSR). The lifted result is the one kept. Slow: for a look in the game.
//!
//! Patched code runs translated ([`STOCK`]): a hook answers only when no ExeFS patch of the build writes its piece's
//! routine (`host_sys::info::exefs_overlaps`, asked once a piece); patched, or a host that cannot tell, every call runs
//! lifted, declined as "patched or unknown code", in check mode too.
//!
//! The float status, as the cloth's ([`gate_open`], [`FPSR_IN`]): the kernels run with flush to zero as the guest thread
//! has it (FPCR.FZ), behind the float-mode gate (FPCR at its default but FZ). The lift raises none of FPSR's cumulative
//! flags, so a kernel is told every one of them is set already and reports none; FPSR is left as it was, and check mode
//! compares it against the lifted code's (both left as they were).
//!
//! The log: a `crowd` line at most every 10 s while calls come, and at the close with a `crowd declines` line a piece
//! ([`stats`]); in check mode the first mismatch's detail.
#![allow(unsafe_code)]

mod choose;
mod ffi;
mod layout;
mod stats;
// (the capsule and neighbour hooks: unwired, run by the tests alone)
#[cfg_attr(not(test), allow(dead_code))]
mod whole;

use core::sync::atomic::{AtomicU8, Ordering::Relaxed};

use game_sites::{SiteCx, SiteFn, SiteId};
use host_sys::ctx::Ctx;
use native_hook::Stock;

/// How the crowd runs (`HOS_NATIVE_CROWD`).
pub use native_hook::Mode;

/// The switch.
const SWITCH: &str = "HOS_NATIVE_CROWD";

/// `HOS_NATIVE_CROWD` as read (bit 7: its start line not yet logged; 0xff: not read).
static MODE: AtomicU8 = AtomicU8::new(0xff);
const UNLOGGED: u8 = 0x80;

/// Whether check mode's compare at the loop's way out has no site in this build (said in the start line).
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

/// `HOS_NATIVE_CROWD`, read once.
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
                "crowd: the collision avoidance's choice loop on the host ({SWITCH}{})",
                if mode == Mode::Check {
                    "=check: each call compared with the lifted code, which is kept"
                } else {
                    ", on by default; =0 runs it lifted"
                }
            ));
            if mode == Mode::Check && END_MISSING.load(Relaxed) != 0 {
                host_sys::log::info(
                    "crowd: this build places no crowd.chooseEnd: the choice loop's answers are not compared",
                );
            }
        }
    }
    mode_of(m)
}

/// The crowd's engine callbacks, by site: none with `HOS_NATIVE_CROWD=0`; the loop's way out (check mode's compare)
/// only in check mode. Called once at start (`game_core::engine::install`).
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    let m = mode();
    let mut v = Vec::new();
    if m == Mode::Off {
        return v;
    }
    v.extend_from_slice(ENGINE);
    if m == Mode::Check {
        END_MISSING.store(u8::from(!end_placed()), Relaxed);
        v.push(("crowd.chooseEnd", choose::on_choose_end as SiteFn));
    }
    v
}

/// Whether this build's lift placed check mode's compare at the loop's way out (the build's site table, not the row's
/// presence in the host's).
fn end_placed() -> bool {
    SiteId::by_name("crowd.chooseEnd").is_some() && game_sites::placed_in_build("crowd.chooseEnd") == Some(true)
}

/// Whether each piece's code is the game's own, by piece ([`stats::Piece`]'s order; layout.rs's spans): a hook asks
/// first, before any guest read, and a piece a patch of the build may write (or a host that cannot tell) runs every
/// call translated, declined as "patched or unknown code" (native-hook's README, "Patched code runs translated").
pub(crate) static STOCK: [Stock; stats::PIECES] =
    [Stock::new(&layout::CAPSULE_CODE), Stock::new(&layout::AGENT_CODE), Stock::new(&layout::CHOOSE_CODE)];

/// The hooks, on from the start: the choice loop alone. The capsule and neighbour routines are left unwired (slower than
/// the lift: the module's table); their hooks ([`whole::on_capsule`], [`whole::on_agent`]) have no site and are run by
/// the crate's tests only.
const ENGINE: &[(&str, SiteFn)] = &[("crowd.choose", choose::on_choose)];

/// At the close (the game's shutdown): the run's counts, and a line a piece with the reasons calls ran lifted.
pub fn end() {
    if mode() != Mode::Off {
        stats::end();
    }
}

/// `HOS_AB`'s side that runs the switch off (`HOS_AB=HOS_NATIVE_CROWD=0`): this call runs lifted. Asked once a call,
/// on the plain path only (check mode is not measured): each call is answered alone, nothing kept between two, so a
/// flip between any two calls is safe. One relaxed load when no A/B runs.
fn ab_off() -> bool {
    host_sys::paths::ab_value(c"HOS_NATIVE_CROWD", 1) == 0
}

/// The kernels' float-mode gate. The lift computes the game's floats by the host's model
/// (builder/crates/sem/src/fp.rs): FPCR.FZ and DN are read, NaNs are the Arm's, and none of FPSR's cumulative flags
/// (IOC, DZC, OFC, UFC, IXC, IDC) is raised. A kernel is written for FPCR at its default but FZ (round to nearest, no
/// DN, AHP, FZ16, trap enables or FEAT_AFP bits): that is the gate, whatever FPSR holds. The lifted code raises no
/// cumulative flag, so the host raises none either: each kernel is taken to start with every one of them set already
/// ([`FPSR_IN`], so it has none to add: the kernels' interface has no status result), and FPSR is left as it was.
pub(crate) fn gate_open(fpcr: u64) -> bool {
    fpcr & native_hook::regs::FPCR_NOT_PLAIN == 0
}

/// The float status a kernel is told is set already: IOC, DZC, OFC, UFC, IXC, IDC. (The kernels' interface says so
/// itself: they report no status, and the guest's is left as it was.)
#[cfg_attr(not(test), allow(dead_code))]
pub(crate) const FPSR_IN: u32 = native_hook::regs::FPSR_FLAGS;

/// The lowest guest address a kernel may touch, as `hook_read`'s (host/game_guest.c `hos_hook_read`): below it, the
/// call is declined and the lifted code takes the fault as the game's own, with the guest's PC for the crash report.
const LOW_GUEST: u64 = 0x10_0000;

/// The kernels' resolver of the ranges a routine reads: the host pointer of `[a, a + n)` by the host's range check,
/// or null (also for a start below [`LOW_GUEST`]).
extern "C" fn range(a: u64, n: u64) -> *mut core::ffi::c_void {
    if a < LOW_GUEST {
        return core::ptr::null_mut();
    }
    native_hook::mem::host(a, n).map_or(core::ptr::null_mut(), <*mut u8>::cast)
}

/// The kernels' resolver of the ranges a routine writes: as [`range`], and null when any byte lies in the game's loaded
/// image (every module the host reports: rtld, main, the subsdks, the sdk; their code and data, which the routine never
/// writes). The same on the plain path and in check mode.
extern "C" fn store(a: u64, n: u64) -> *mut core::ffi::c_void {
    let (base, end) = host_sys::info::image_span();
    let main = host_sys::info::main_image();
    if (end > base && native_hook::mem::overlaps(a, n, base, end - base))
        || (main.size != 0 && native_hook::mem::overlaps(a, n, main.base, main.size))
    {
        return core::ptr::null_mut();
    }
    range(a, n)
}

/// The context of the running hook.
fn ctx(cx: &mut SiteCx<'_, '_>) -> *mut Ctx {
    native_hook::regs::ctx(cx)
}

/// Serialises the tests that use the crate's shared state (the mode, the totals).
#[cfg(test)]
static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

/// A test's start: the stand-in host empty, the mode `m`, the totals at zero, nothing pending. Hold the guard for the
/// test.
#[cfg(test)]
pub(crate) fn test_start(m: Mode) -> std::sync::MutexGuard<'static, ()> {
    let g = TEST_LOCK.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    host_sys::fake::reset();
    host_sys::fake::set_build("test", layout::BUILD);
    // (no patch: every piece stock, asked again)
    host_sys::info::set_exefs_writes(Some(vec![]));
    for s in &STOCK {
        s.forget();
    }
    MODE.store(m as u8, Relaxed);
    stats::reset();
    choose::PENDING.set(None);
    whole::KERNELS.set(whole::Kernels::REAL);
    choose::KERNEL.set(choose::real_kernel);
    g
}

#[cfg(test)]
mod tests;
