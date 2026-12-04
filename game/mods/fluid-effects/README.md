# Fluid effects (`system/fluid-effects`)

This built-in mod owns two switches on the **Detail** page, under **More graphics settings** in the **Graphics** tab. Both default to Off and are saved in the profile’s `settings.toml`.

- `fluid_simulation_off` stops the game’s fluid manager. That stops the fluid effects on the original simulated turf and ground mist.
- `ground_mist_off` hides the low ground mist. Its simulation and the original simulated turf keep running.

`FluidEffects` in `src/lib.rs` checks the manager’s type before applying or clearing the simulation switch at frame acquire. It uses the mod API’s `memory.read` and `memory.write` permissions. It owns the mist program keys and registers the native mod API's `gfx().skip_draws()` hooks when Hide ground mist is on. Clearing the switch releases the hooks.

## Tests

`cargo test -p sysmod-fluid-effects` checks the saved defaults and exercises stop and resume with fake game memory, including a replacement manager and a failed resume. On Windows, run Cargo through `python -I scripts/dev.py cargo -- test -p sysmod-fluid-effects`.
