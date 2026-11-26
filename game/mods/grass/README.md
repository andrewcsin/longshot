# Grass (`system/grass`)

A system mod.

How far the short grass blades reach, and each area's simulated turf: the broad field grass the game's fluid
simulation animates. Both were the renderer's (`gpu/vk/grass_distance.h`, the Simulated turf page's
`gpu/vk/menu/sim_turf_settings.h`); the renderer keeps only the turf page's link and the turf's buffers, whose sizes
follow the demand these settings make.

## Settings and keys

- `grass_distance` (choice: Game's, 2x, 3x, 4x; Game's; Graphics tab, Detail). The short blades' radius (22 m) and both
  of their fades (12 to about 20 m) times that factor. `LONGSHOT_SET=system/grass:grass_distance=<0 to 3>` sets it for
  one run (it replaces the switch `RX_VK_GRASS_DISTANCE`, which is gone).
- The Simulated turf page (`sim_turf_settings`): `sim_turf_global_multipliers` (toggle), the four multipliers
  `sim_turf_fade_start_multiplier`, `sim_turf_density_multiplier`, `sim_turf_minimum_blades_multiplier`,
  `sim_turf_far_power_multiplier` (0 to 100, kept in tenths and shown scaled, `"displayScale": 0.1`: 10 reads 1.0x),
  the area's four values `sim_turf_fade_start` (kept in tenths of a metre, shown in metres), `sim_turf_density`,
  `sim_turf_minimum_blades`, `sim_turf_far_power` (kept in hundredths, shown as the exponent), and the
  button `sim_turf_reset_area`.

All but the button are kept in `longshot_options.ini` under the keys the renderer's rows had. Each area's own edits are
kept in `sim_turf_settings.ini` beside it, in the renderer's page's format, so players' presets carry over. No keys.

## API and permissions

A Rust system mod. Grass distance holds five `gfx.programs.scaleConstant` hooks (**`gfx.constants`**), word 75 of the
compute program `383a566958350efe`'s `c3` (the radius) and words 46 and 47 of `43ec86f35fd937b9`'s and
`8a8304edb7bdf4bf`'s (the fades, each a reciprocal: `reciprocal`), on the copy the GPU reads; at Game's it holds none,
so the renderer copies nothing. A change sets their factor (`setFactor`).

The turf's words are written into the game's memory directly, as Longshot's own game code writes it: the resource is
found from the named locations `turf.sceneManager` and `turf.resourceVtable` (`game/sites/sites.toml`), so a build
that names neither leaves the turf as the game has it. Turning the mod off writes the current area's words back as the
game had them.

While no area's turf is ready the four value rows and Reset current area are locked (`settings.setLocked`), with
"Visit an area with simulated turf to tune it." under their help; Reset current area stays locked, "This area has no
edits of its own to reset.", while the area has none.

The mod's own changes to an area's value rows (showing its profile) are told back to it as changes; it tells them
from the player's by the value it last showed. So a player setting a value row to exactly the value it already shows
is not recorded in that area's preset: the area keeps following its installed profile for that word.

## Tests

`cargo test -p sysmod-grass` (the turf on a map of bytes, the hooks' options as the renderer takes them), and
`Longshot.exe mod test game/mods/grass` (the hooks' factor following the setting in the fake game, the rows).

## In the game

Grass distance at Game's, 2x and 4x in a field (Hyrule Field, Kokiri Forest's tufts): the blades reach that much
further, and the log says `vk: program hooks: program 383a566958350efe c3 word 75 22 -> 88` at 4x. The turf page's
rows in an area: they show its profile, scaled (a multiplier `1.0x`, Fade start in metres), a change applies at once,
Reset current area restores it. On the title screen (no area) the value rows and Reset are greyed with their reason.
