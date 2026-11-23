//! Script mods: the Engine trait, QuickJS-ng behind its own small bindings, budgets and faults, TypeScript through oxc,
//! source maps.
//!
//! game/DESIGN.md says what this crate owns and how it fits with the others ("The script engine", "Threads").
//!
//! - [`qjs`]: QuickJS-ng (`third_party/quickjs-ng`, compiled by `build.rs` with the shim `shim/qjs_shim.c`) behind a
//!   safe layer; the only module with `unsafe`, each block with its `SAFETY:` line. The allow is on that module alone,
//!   so the compiler holds every other module to the workspace's `unsafe_code = "deny"`;
//! - [`heap`]: a mod's heap counter, which its interpreter and its workers' charge.

pub mod heap;
#[allow(unsafe_code)]
pub(crate) mod qjs;
