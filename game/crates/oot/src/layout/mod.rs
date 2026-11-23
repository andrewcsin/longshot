//! Every named guest address and field offset of the game's, and the `#[repr(C)]` mirrors of its structs.
//!
//! Feature code everywhere names these, never a number: `layout::actor::LIFE.read(actor)`. Each item keeps the C's
//! comment, in plain English. A function at a fixed address of this build is a [`guest::GameFn`] here; one the builds
//! name is a [`crate::locations::Location`] instead.

pub mod engine;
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
pub mod sysmods;
pub mod fixes;
