//! Native engine hooks for the small geometry routines on the physics side of the game.
#![allow(unsafe_code)]

mod damping;
mod layout;
mod leaves;
mod stats;

use std::sync::atomic::{AtomicU8, Ordering::Relaxed};

use game_sites::SiteFn;
use native_hook::Mode;

#[derive(Clone, Copy)]
enum Piece {
    Box,
    MatrixQuat,
    QsPoint,
    Damping,
}

impl Piece {
    const COUNT: usize = 4;

    fn name(self) -> &'static str {
        match self {
            Self::Box => "box-transform",
            Self::MatrixQuat => "matrix-quat",
            Self::QsPoint => "qs-point",
            Self::Damping => "damping",
        }
    }
}

type Callback = (&'static str, SiteFn);
type Group = (Piece, &'static [Callback], &'static [Callback]);

// Each piece installs on its own. The two matrix entries use the same kernel.
const GROUPS: &[Group] = &[
    (Piece::Box, &[("glue.boxTransform", leaves::box_transform)], &[]),
    (
        Piece::MatrixQuat,
        &[("glue.matrixQuat", leaves::matrix_quat), ("glue.matrixQuatCopy", leaves::matrix_quat_copy)],
        &[],
    ),
    (Piece::QsPoint, &[("glue.qsPoint", leaves::qs_point)], &[]),
    (
        Piece::Damping,
        &[("glue.damping", damping::on_loop)],
        &[("glue.dampingStep", damping::on_step), ("glue.dampingEnd", damping::on_end)],
    ),
];

const SWITCH: &str = "HOS_NATIVE_GLUE";
const UNREAD: u8 = 0xff;
const UNLOGGED: u8 = 0x80;
static MODE: AtomicU8 = AtomicU8::new(UNREAD);

fn mode_bits() -> u8 {
    let bits = MODE.load(Relaxed);
    if bits != UNREAD {
        return bits;
    }
    let read = native_hook::read_mode(SWITCH) as u8 | UNLOGGED;
    match MODE.compare_exchange(UNREAD, read, Relaxed, Relaxed) {
        Ok(_) => read,
        Err(bits) => bits,
    }
}

fn mode_of(bits: u8) -> Mode {
    match bits & !UNLOGGED {
        0 => Mode::Off,
        1 => Mode::On,
        _ => Mode::Check,
    }
}

fn mode() -> Mode {
    mode_of(mode_bits())
}

fn mode_at_call() -> Mode {
    let bits = mode_bits();
    let mode = mode_of(bits);
    if bits & UNLOGGED != 0 && MODE.compare_exchange(bits, bits & !UNLOGGED, Relaxed, Relaxed).is_ok() {
        match mode {
            Mode::On => host_sys::log::info("glue: host kernels enabled (HOS_NATIVE_GLUE, =0 runs lifted)"),
            Mode::Check => host_sys::log::info("glue: comparing host kernels with the lift (HOS_NATIVE_GLUE=check)"),
            Mode::Off => {}
        }
    }
    mode
}

fn native_enabled() -> bool {
    host_sys::paths::ab_value(c"HOS_NATIVE_GLUE", 1) != 0
}

/// The engine installs these at startup. The whole-function checks run the lift through the entry itself.
#[must_use]
pub fn callbacks() -> Vec<Callback> {
    let mode = mode();
    let mut callbacks = Vec::new();
    if mode != Mode::Off {
        for &(_, entries, check_sites) in GROUPS {
            callbacks.extend(entries);
            if mode == Mode::Check {
                callbacks.extend(check_sites);
            }
        }
    }
    callbacks
}

/// Flush the calling thread's counters and report the run's totals.
pub fn end() {
    if mode() != Mode::Off {
        stats::end();
    }
}

#[cfg(test)]
mod tests;
