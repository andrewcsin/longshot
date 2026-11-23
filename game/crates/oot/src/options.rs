//! The game's option ids the Rust reads while the Insert menu's C rows still keep them (game/options.h, where every id
//! of the game's is; the values must be the same, tests/test_oot_fov_rust.py checks them). A setting a system mod owns
//! is read by its key through the settings API; an id here is only for a C caller that is not replaced yet.

/// Gameplay's vertical field of view, percent of the game's current angle; 100 is unchanged.
pub const FOV: i32 = 51;
