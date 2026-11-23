//! Skip title screen, a system mod: a launch starts with the most recent saved game instead of the title screen
//! (ported from `host/oot_autoload.c`, with two of its bugs fixed: game/DESIGN.md, "Fixed on the way" 1 and 2).
//!
//! The remake has one save the player chooses; the title screen and its file list need a press of A to carry on
//! with it, so the mod presses A as the game waits on each, and the game loads its own save. Off, the title screen
//! is the game's. [`machine`] decides when to press; [`told`] carries the game's waits from its sites; [`saves`]
//! finds whether there is a save at all.

pub mod machine;
pub mod saves;
pub mod told;
