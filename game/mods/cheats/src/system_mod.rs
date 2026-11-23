//! How the crate becomes the system mod `system/cheats` once the API's wiring is stable. Nothing here implements
//! `api::Mod` yet: this is the plan, kept beside the code it plugs in.
//!
//! **The manifest.** Id `system/cheats`, name "Cheats", the rows of [`crate::settings::settings`], and the
//! permissions (`game/modapi/schema/api.toml`):
//!
//! - `memory.read` and `memory.write` (the unsafe tier): the VM reads and writes the game's memory by address;
//! - `input.read`: opcode 8's buttons;
//! - a way to read the other mods' `cheats/` folders, which no permission gives today (`longshot/files` is the mod's
//!   own folder only, `mods.inspect` lists the mods but not their files). Either a system-only permission
//!   (`mods.cheats`, as `mods.inspect` is `system = true`) or `files` growing a read of another mod's `cheats/`.
//!
//! **What it needs from the API**, behind this crate's traits:
//!
//! - [`crate::Memory`]: reads and writes made at once, in the VM's order, so a read sees the run's own writes (the
//!   memory service queues writes to the frame's serial point and allows 64 writes and 256 KiB a frame, which one
//!   loop of a cheat can pass); the bases of main and the heap, and the end of main's code (`memory.regions` lists
//!   the modules' parts, but does not say which is main's code). The writes go through the journal like any memory
//!   write, so turning the mod off puts back what the cheats changed (the C left it changed).
//! - [`crate::Buttons`]: the controller's buttons as `HidNpadButton` bits, 0 while the menu is open
//!   (`input.pad.state` gives named buttons).
//! - [`crate::CheatSource`]: the mods that were on at the start, their `cheats/` folders' file names and bytes.
//! - [`crate::SwitchStore`]: the cheats' switches, kept as the C kept them in `mods.json` (`"cheats"`), or in the
//!   mod's global storage under the same keys (a move to say in the release notes).
//! - The build id of the game's code, for [`crate::BuildId`].
//! - The Mods tab's list of cheats (name, mod, kind, note, switch) and its switch, through `game/game.h` in place of
//!   `cheat_info` and `cheat_set`.
//!
//! **Its life.**
//!
//! - `start`: [`crate::Cheats::load`], then log [`crate::LoadReport::log_lines`].
//! - `frame` (the acquire phase): [`crate::Cheats::frame`]. The C ran at each frame the game presented (`nn_vi.c`);
//!   the acquire phase runs once a game frame, which is the same count.
//! - `setting_changed`: the cheat rows' values are read by the game side (`oot`) through `Published` values, as
//!   the hearts, flight, camera and speed features move there; this mod only declares them.
//! - `stop`: nothing of its own; the journal undoes the writes and the rows.
