//! What every stage of the builder (`longshot-build`) shares.
//!
//! The builder turns a player's own dump into a game folder in stages (`docs/dev/reference/build.md`): read the game
//! files, lift the game's code, compile, finish. Each stage is a crate of its own; this one holds what they have in
//! common, so that they say the same things the same way:
//!
//! - [`report`]: the lines the builder apps read on stdout (`@@stage`, `@@progress`, ..., or RecompLauncher's
//!   `progress`/`error`/`check` with `--prepare`), from any thread;
//! - [`Error`]: what stops a build, as the sentence a player reads, or as a plain error with its cause;
//! - [`jobs`] and [`memory`]: how many workers a step may run, and the gate that starts a big one only when the memory
//!   free holds it;
//! - [`fsx`]: the file operations a build needs to be safe against a stopped run, a full disk or an antivirus (atomic
//!   writes, copies, links);
//! - [`key`]: the hashes the caches are keyed by;
//! - [`lock`]: one build at a time in a work folder.

pub mod fsx;
pub mod jobs;
pub mod key;
pub mod lock;
pub mod memory;
pub mod report;

mod error;
mod sys;

pub use error::{Error, IoContext, Result};
pub use sys::stay_awake;
