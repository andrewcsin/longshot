# Photo Mode

An example of `longshot/camera` with `longshot/input` ([the camera guide](../../../docs/modding/camera.md)): the keybind
setting `photo` (P, or Minus with the right stick pressed in) takes the camera where it is under the claim `camera`, keeps
the controller from Link with an exclusive pad filter (the claim `input.pad`), and flies: the left stick moves, the right
stick or the mouse (a pointer capture) turns, the D-pad's up and down change the field of view. Pressing it again gives
everything back. Where the game build can (none yet), it also pauses the game (`game.pause`) and hides the HUD
(`hideGameHud`); its tests show both with the fake game told the game can.

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/photo-mode
```

Permissions: `state.read`, `input.read`, `input.write`, `camera.write`. Claims: `camera`. Plain JavaScript: no build.
