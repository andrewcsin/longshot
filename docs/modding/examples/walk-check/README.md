# Walk Check

Press G and the ground around Link is walked by the game's own collision and drawn over the scene: green where he can walk,
yellow where something solid is in the way, red where the ground ends. A yellow mark with nothing drawn at it is an invisible
wall; a red one in the middle of a floor is a gap in its collision; a door no green reaches cannot be walked to. G again
clears it. For whoever makes a [map](../../content.md#maps), whose own model is checked as it is
[prepared](../../content.md#what-the-log-says-of-your-content) too.

What it shows:

- `capsuleCast` and `ray` of `longshot/world`, asked in batches with `Promise.all` inside the 64 a frame a mod has, and a check
  that stops when another starts, the map changes or it is cleared;
- shapes of the world layer (`gfx.world.line`), released together;
- a key of the mod's own (`[[settings]]`, `keybind`; `action` of `longshot/input`), and `has()` for a build that casts nothing.

Its permissions: `state.read` for Link and the casts, `input.read` for the key, `gfx.world` for the lines.

Its tests ([test/walk.test.ts](test/walk.test.ts)) run over the fake game, which has no collision: what is drawn over a real
ground is a game run's to show, which is yet to be made.

```sh
Longshot.exe mod test docs/modding/examples/walk-check
```
