//! What a native area's hooks share. A native area runs pieces of the game's code on host kernels that give the game's
//! results bit for bit (the cloth, `HOS_NATIVE_CLOTH`, is the first; docs/dev/reference/native-cloth/), from engine
//! callbacks on hook sites. Every such area needs the same few things around its kernels, and they are here, so that
//! each area's crate holds only what is its own (its layouts, its pieces' names, its kernels and their FFI):
//!
//! - [`Mode`] and [`read_mode`]: an area's switch (`=0` lifted, unset or `1` native, `check` both compared), by the
//!   switches' one rule ([`switch_on`]);
//! - [`regs`]: the registers at the site, copied out and put back ([`Regs`]), and the float status: FPCR.FZ read,
//!   the float-mode gate, FPSR never written (the lift raises no cumulative flag);
//! - [`mem`]: guest memory checked by the host's range check alone, resolved once a call ([`mem::Span`]);
//! - [`check`]: check mode's copies in a thread's scratch, their byte compare, and the compare of the registers a
//!   caller can see (the callee-saved ones, FPSR), each difference in words;
//! - [`stats`]: the counts, per thread and in total, the log's line at most every 10 s, the first mismatch said once;
//! - [`declines`]: why records run lifted, a reason each, and its lines;
//! - [`stock`]: whether a piece's code is the game's own, no ExeFS patch of the build writing it ([`Stock`]);
//! - [`fp`]: the host's float control (MXCSR) around a kernel: [`fp::at_default`] enters it at the word its proof had.
//!
//! The text an area logs (its lines' heads, its pieces' names) is the area's own; this crate packs and writes it.
#![allow(unsafe_code)]

pub mod check;
pub mod declines;
pub mod fp;
pub mod mem;
pub mod regs;
pub mod stats;
pub mod stock;

pub use regs::Regs;
pub use stock::Stock;

/// How an area runs (its `HOS_NATIVE_<AREA>` switch).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    /// Everything lifted.
    Off,
    /// The kernels where they give the game's bits, the rest lifted (the default).
    On,
    /// Both, compared; the lifted result kept.
    Check,
}

/// A switch by the switches' one rule (`env_on`): unset, "", "0", "false", "off" or "no" (any case) is off.
#[must_use]
pub fn switch_on(name: &str) -> bool {
    host_sys::paths::switch(name).is_some_and(|v| value_on(&v))
}

/// A switch's value by the switches' one rule: "", "0", "false", "off" or "no" (any case, spaces and tabs around it
/// aside) is off.
#[must_use]
pub fn value_on(v: &str) -> bool {
    let t = v.trim_matches([' ', '\t']);
    !(t.is_empty() || ["0", "false", "off", "no"].iter().any(|w| t.eq_ignore_ascii_case(w)))
}

/// An area's mode from its switch `name`: unset is [`Mode::On`], off by the switches' rule is [`Mode::Off`], a value
/// starting with `c` (any case) is [`Mode::Check`], any other [`Mode::On`].
#[must_use]
pub fn read_mode(name: &str) -> Mode {
    match host_sys::paths::switch(name) {
        None => Mode::On,
        Some(v) if !value_on(&v) => Mode::Off,
        Some(v) if v.trim_start().starts_with(['c', 'C']) => Mode::Check,
        Some(_) => Mode::On,
    }
}

#[cfg(test)]
mod tests;
