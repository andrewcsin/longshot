//! Script mods: the Engine trait, QuickJS-ng behind its own small bindings, budgets and faults, TypeScript through oxc,
//! source maps.
//!
//! game/DESIGN.md says what this crate owns and how it fits with the others ("The script engine", "Threads").
//!
//! - [`engine`]: the [`Engine`](engine::Engine) and [`Runtime`](engine::Runtime) traits, the boundary between the API
//!   and an interpreter;
//! - [`limits`], [`budget`], [`error`]: every limit of the sandbox, the accounting of budgets and faults, the errors;
//! - [`watchdog`]: the one thread that has a runtime whose call is past its budget look at its deadline;
//! - [`heap`]: a mod's heap counter, which its interpreter and its workers' charge;
//! - [`files`]: a mod's own files as its runtime reads them;
//! - `qjs`: QuickJS-ng (`third_party/quickjs-ng`, compiled by `build.rs` with the shim `shim/qjs_shim.c`) behind a safe
//!   layer; the only module with `unsafe`, each block with its `SAFETY:` line. The allow is on that module alone, so the
//!   compiler holds every other module to the workspace's `unsafe_code = "deny"`.

pub mod budget;
pub mod engine;
pub mod error;
pub mod files;
pub mod heap;
pub mod limits;
#[allow(unsafe_code)]
pub(crate) mod qjs;
pub mod watchdog;

pub use engine::{Deadline, Engine, EngineError, Fault, FaultKind, HeapStats, InterruptHandle, Limits, Runtime, RuntimeHost};
