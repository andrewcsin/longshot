//! The game itself, typed: its addresses and fields, its structs, calls into it, the game services and the core fixes.
//!
//! game/DESIGN.md says what this crate owns and how it fits with the others. In short:
//!
//! - [`layout`]: every named guest address and field offset, and the `#[repr(C)]` mirrors of the game's structs.
//!   No raw offset is written anywhere else; [`mem`] reads and writes them, bounded.
//! - [`locations`]: the functions and data each game build names; [`call`]: calling the game's functions.
//! - [`flags`] and the game services the API reads through: [`actors`], [`attach`], [`camera`], [`items`], [`pad`],
//!   [`pause`], [`player`], [`queries`], [`rays`], [`rewards`], [`rules`], [`skips`], [`songs`], [`spawn`],
//!   [`state`], [`texts`], [`watch`], [`travel`].
//! - The core, always on: [`fixes`], [`state_tap`], [`menus`], [`session`], and [`engine::install`], which installs
//!   every engine callback of `game/sites.def` that belongs to the core.
//! - [`sysmods`]: the typed game access the system mods are written with, and the published values their outcome
//!   sites read.
//! - [`fov`] and [`options`]: the C site's `hos_oot_fov` (over [`sysmods::fov`]) and the option ids it reads, until the
//!   C site runtime is replaced.
//!
//! There is no `unsafe` here: guest memory is the `guest` crate's, the host is `host-sys`'s. (One `no_mangle`, the C
//! site's `hos_oot_fov` in [`fov`], allowed on that item alone.)

pub mod call;
pub mod layout;
pub mod locations;
pub mod mem;

pub mod flags;

pub mod actors;
pub mod attach;
pub mod spawn;
pub mod queries;
pub mod items;
pub mod rewards;
pub mod rules;
pub mod skips;
pub mod songs;
pub mod camera;
pub mod pad;
pub mod pause;
pub mod player;
pub mod rays;
pub mod state;
pub mod texts;
pub mod watch;
pub mod state_tap;
pub mod menus;
pub mod travel;
pub mod session;
pub mod debug;
pub mod bridge;
pub mod video;

pub mod engine;
pub mod fixes;
pub mod sysmods;

pub mod fov;
pub mod options;
