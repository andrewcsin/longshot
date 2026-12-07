//! Native engine hooks for the small geometry routines on the physics side of the game.
#![allow(unsafe_code)]

mod damping;
mod layout;
mod leaves;
mod stats;

use std::sync::{
    Arc,
    atomic::{AtomicU8, Ordering::Relaxed},
};

use game_sites::{Handler, SiteFn};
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

type Callback = (&'static str, Handler);

struct Entry {
    wired: bool,
    name: &'static str,
    on: Handler,
    ab: Handler,
    check: SiteFn,
}

impl Entry {
    fn handler(&self, mode: Mode, ab: bool) -> Handler {
        match mode {
            Mode::Check => Handler::Fn(self.check),
            _ if ab => self.ab.clone(),
            _ => self.on.clone(),
        }
    }
}

struct Group {
    piece: Piece,
    entries: &'static [Entry],
    observers: &'static [(&'static str, SiteFn)],
}

// Each group owns its entries and observers. The two quaternion entries can be timed independently. No entry is wired
// since main's #2235 (fe0f4577d): its lift got faster than each geometry kernel (ns a call, the kernel alone against
// the lift, offline bench), so nothing is installed and the lift runs every call.
const GROUPS: &[Group] = &[
    Group {
        piece: Piece::Box,
        entries: &[Entry {
            // slower (48.07 against 33.21), left unwired
            wired: false,
            name: "glue.boxTransform",
            on: Handler::C(leaves::box_transform::<false>),
            ab: Handler::C(leaves::box_transform::<true>),
            check: leaves::check_box_transform,
        }],
        observers: &[],
    },
    Group {
        piece: Piece::MatrixQuat,
        entries: &[
            Entry {
                // slower (16.35, and about 7 for the float-control guard it needs, against 18.32), left unwired
                wired: false,
                name: "glue.matrixQuat",
                on: Handler::C(leaves::matrix_quat::<false>),
                ab: Handler::C(leaves::matrix_quat::<true>),
                check: leaves::check_matrix_quat,
            },
            Entry {
                // slower (16.90, and about 7 for the float-control guard it needs, against 19.23), left unwired
                wired: false,
                name: "glue.matrixQuatCopy",
                on: Handler::C(leaves::matrix_quat_copy::<false>),
                ab: Handler::C(leaves::matrix_quat_copy::<true>),
                check: leaves::check_matrix_quat_copy,
            },
        ],
        observers: &[],
    },
    Group {
        piece: Piece::QsPoint,
        entries: &[Entry {
            // slower (18.08 against 3.54), left unwired
            wired: false,
            name: "glue.qsPoint",
            on: Handler::C(leaves::qs_point::<false>),
            ab: Handler::C(leaves::qs_point::<true>),
            check: leaves::check_qs_point,
        }],
        observers: &[],
    },
    Group {
        piece: Piece::Damping,
        entries: &[Entry {
            // A padding copy can expose the skipped spills if the reader runs at the matching stack depth.
            wired: false,
            name: "glue.damping",
            on: Handler::Fn(damping::on_loop),
            ab: Handler::Fn(damping::on_loop),
            check: damping::on_loop,
        }],
        observers: &[("glue.dampingStep", damping::on_step), ("glue.dampingEnd", damping::on_end)],
    },
];

fn enabled_groups() -> impl Iterator<Item = &'static Group> {
    GROUPS.iter().filter(|group| group.entries.iter().any(|entry| entry.wired))
}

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

fn counted(handler: Handler) -> Handler {
    let Handler::C(callback) = handler else { return handler };
    // A shared handler uses the dispatcher, which records the site's hits and cost.
    Handler::Shared(Arc::new(move |cx| {
        // SAFETY: the engine site's context is live for the call, and the callback only reads it.
        unsafe { callback(cx.guest().as_raw()) }
    }))
}

/// The engine installs these at startup. The whole-function checks run the lift through the entry itself.
#[must_use]
pub fn callbacks() -> Vec<Callback> {
    let mut callbacks = Vec::new();
    // (with no piece wired the switch is not announced: nothing it names runs)
    if enabled_groups().next().is_none() {
        return callbacks;
    }
    let mode = mode_at_call();
    if mode != Mode::Off {
        // The plan is fixed before the guest starts. The selected A/B callbacks still read
        // the live side on every call.
        let ab = host_sys::paths::switch("HOS_AB").is_some_and(|value| value.starts_with("HOS_NATIVE_GLUE="));
        let profile = native_hook::switch_on("HOS_FRAME_COST");
        for group in enabled_groups() {
            callbacks.extend(group.entries.iter().filter(|entry| entry.wired).map(|entry| {
                let handler = entry.handler(mode, ab);
                (entry.name, if profile { counted(handler) } else { handler })
            }));
            if mode == Mode::Check {
                callbacks.extend(group.observers.iter().map(|&(name, f)| (name, Handler::Fn(f))));
            }
        }
    }
    callbacks
}

/// Flush the calling thread's counters and report the run's totals.
pub fn end() {
    if enabled_groups().next().is_some() && mode() != Mode::Off {
        stats::end();
    }
}

#[cfg(test)]
mod tests;
