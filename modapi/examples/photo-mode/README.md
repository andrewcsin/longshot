# Photo Mode

An example of `longshot/camera` with `longshot/input` ([the camera guide](../../../docs/modding/camera.md)): the keybind
setting `photo` (P, or Minus with the right stick pressed in) takes the camera where it is under the claim `camera`, keeps
the controller from Link with an exclusive pad filter (the claim `input.pad`), and flies: the left stick moves, the right
stick or the mouse (a pointer capture) turns, the D-pad's up and down change the field of view. Pressing it again gives
everything back. It also holds the game still (`game.pause`: Link, the enemies, the effects and the game's timers stop
while the camera flies) and hides the game's HUD (`hideGameHud`); on a game build without them it flies over a world
that goes on, and its tests show both.

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/photo-mode
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

Permissions: `state.read`, `input.read`, `input.write`, `camera.write`. Claims: `camera`.
