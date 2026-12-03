# Graphics detail (`system/detail`)

A system mod.

The detail rows the Quality preset's tiers set, each lighter or heavier than the game's own: how far models keep their
full detail, how far trees and bushes keep theirs, ambient occlusion, bloom, depth of field, the water's reflections,
the volumetric fog and the particles. Each row's Game's (its default, Switch 2 (Default)'s) changes nothing, and its
sites stay dormant. Turning it off gives the game its own picture from the next frame: nothing is left written.

## Settings and keys

All choices, kept in the options file, in the Graphics tab's Detail section after Steady sun shadows, set by the
Quality preset (`engine_rules::DETAIL` in `longshot-game`):

- `lod_distance` (75%, 88%, Game's, 125%, 150%, 200%; Game's): the scene's model LOD start coefficient (docked and
  handheld) times the factor.
- `foliage_distance` (60%, 75%, Game's, 125%, 150%; Game's): the foliage view's six tree and ornament distances times
  the factor, its undergrowth's two times the factor (0.25 or more).
- `ambient_occlusion` (Off, Low, Medium, Game's, High, Highest; Game's): Off skips the SSAO pass from the second frame
  after the start (the frame's end binds the white texture as the AO every frame); Low and Medium halve and quarter
  the SAO path's samples (2 or more, never above the game's), High multiplies them by 1.5, Highest is 16; each 1 to
  16, the game's table.
- `bloom_quality` (Off, Low, Medium, Game's; Game's): Off returns from the bloom's draw (the engine's own off path);
  Low draws it at half its size without its extra blur passes, Medium at three quarters.
- `depth_of_field` (Off, Low, Game's, High; Game's): Off returns from its draw; Low and High set the lens DoF's quality
  to 0 and 2 (never 3: the tap tables hold 0 to 2).
- `water_reflections` (Low, Medium, Game's; Game's): the planar reflection's size at half or three quarters; Low also
  drops its blur passes, at both of their reads.
- `reflection_probes` (Every 4th frame, Every 3rd frame, Every 2nd frame, Game's, 2 faces a frame, 3 faces a frame;
  Game's): the cube map scheduler's faces per unit. The game draws one face of its reflection cube a frame (a full
  refresh in 8 frames, the 7-face burst after a camera jump); the first three give faces only every 4th, 3rd or 2nd of
  the mod's frames (none on the others), the burst at most 2 or 3 faces on the first two; the last two give 2 or 3
  faces where the game asks 1. The frame's face budget is never raised, and is 6 or less where the cap is raised past 1
  or a burst is cut.
- `volumetric_fog` (Low, Medium, Game's; Game's): this frame's resolution scale, each of its three floats at most 0.5
  or 0.75, never above the game's (its volumes are allocated at that size at init).
- `particle_density` (25%, 40%, 60%, Game's; Game's): both emission paths' counts times the factor, and each effect
  limiter group's cap times 0.5, 0.6 or 0.75, rounded up, lowered only and never below 1.

No keys.

## API and permissions

A Rust system mod. Under **`hooks.unsafe`** it sets handlers on its own sites: they are not outcome sites, and they
change registers and values of the game's code, which only the unsafe tier allows. A handler is on only while its row's
choice changes something at its site.

## Sites and hooks

Its own sites (`sites.toml`, the game's 1.1.1): `lod.modelStartCoefDocked`, `lod.modelStartCoefHandheld`,
`foliage.lodDistances`, `foliage.undergrowthDistances`, `ssao.enable`, `ssao.saoSamples`, `bloom.enable`,
`bloom.resolutionScale`, `bloom.exIteration`, `dof.enable`, `dof.cocQualityNear`, `dof.cocQualityFar`,
`reflection.planarScaleX`, `reflection.planarScaleY`, `reflection.planarBlurNum`, `reflection.planarBlurNumLoop`,
`cubemap.faceBudget`,
`volumeFog.resScale`, `vfx.emissionScale`, `vfx.distanceEmissionScale` and `vfx.limiterEmitLimit`. Each handler is
journaled, so the mod's stop takes it away. The registers and fields are named in `src/layout.rs`. The first value
each site changes is logged once a run, and again after its row changes (`detail: vfx.limiterEmitLimit: 12 -> 6`,
`detail: ssao.enable: off`, `detail: volumeFog.resScale: 1.0 -> 0.5`), at most 32 lines a frame.

## Testing

```sh
cargo test -p sysmod-detail
Longshot.exe mod test game/mods/detail
```

## Why it is built in

It needs the unsafe tier, which only a built-in mod gets without the player's code warning.
