//! The mod API: what a mod, a script or a native system mod, can do to the game, and everything that keeps it in
//! bounds (game/DESIGN.md).
//!
//! - [`value`] and [`error`]: the value model and the error classes every call uses;
//! - [`json`] and [`manifest`]: the mods' JSON files read strictly, and `mod.json` checked;
//! - [`call`]: a call's context ([`call::CallCx`]), promises, mod ids;
//! - [`bindings`]: generated from the schema: the types, the per-namespace traits, the function and event tables;
//! - [`services`]: each namespace's service, and the set of them;
//! - [`settings`]: declared settings, the game's own included;
//! - [`loader`] and [`system`]: the mods found, listed, resolved, started and stopped; Longshot's system mods;
//! - [`disk`]: the files, behind a trait (in memory for tests);
//! - [`perms`] and [`claims`]: what the player granted each mod and the prompt that asks; what one mod may own;
//! - [`spirv`]: a mod's shader checked against the effects' template (the renderer's `fx_spirv_check`);
//! - [`storage`]: each mod's own data in three scopes, and the save's moments;
//! - [`mods`]: the [`mods::Mod`] trait of native system mods;
//! - [`script`]: the loader's view of the script engine;
//! - [`watch`]: hot reload's watch of the mods folder and `profile.json`;
//! - [`textures`]: texture packs and recipes (`gfx.textures`) worked out at the start, for the renderer.

pub mod bindings;
pub mod call;
pub mod claims;
pub mod disk;
pub mod error;
pub mod journal;
pub mod json;
pub mod loader;
pub mod manifest;
pub mod mods;
pub mod perms;
pub mod profiles;
pub mod script;
pub mod services;
pub mod settings;
pub mod spirv;
pub mod storage;
pub mod store_disk;
pub mod system;
pub mod textures;
pub mod value;
pub mod watch;

pub use call::{CallCx, Context, ModId, Promise};
pub use error::{ApiError, ApiResult, ErrorClass};
pub use mods::{Manifest, Mod, ModCx, ModError};
pub use value::{CallbackId, Handle, Json, Value};
