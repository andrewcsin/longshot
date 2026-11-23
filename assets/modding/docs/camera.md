# Camera: the view, for mods

`longshot/camera` lets a mod read the camera the game draws with each frame, and set a view in its place: a photo mode, a
replay camera, a first-person view. The design is the spec's 9.10; [the reference](reference.md#longshotcamera) has every
member; [`photo-mode`](../examples/photo-mode) is a worked example. How it works inside the game is
[docs/dev/reference/camera.md](../../../docs/dev/reference/camera.md).

| Permission | Allows |
|---|---|
| `state.read` | `camera.state()` |
| `camera.write` | `camera.override()` and its handle's setters, `game.pause()`, `longshot/ui`'s `hideGameHud()` |

## Reading the camera

```js
import camera from "longshot/camera";

update.on(() => {
  const c = camera.state();          // null on the title screen and while a map loads
  if (c) log.info(c.position, c.target, c.fov);
});
```

`position` is the eye and `target` the point it looks at, in metres along the game's axes (y up, as Link's position).
`fov` is the vertical field of view in degrees, after the player's field-of-view setting, or null while the game has not
told it yet. The record is frozen and the
same within a frame. `overridden` is true while a mod's override sets the view (then the record is that view).

## Setting the view: camera.override

```js
const view = camera.override({ fov: 60 });   // starts where the game's camera is
view.setPosition({ x: 1, y: 2, z: 3 });
view.setTarget({ x: 0, y: 1.5, z: 0 });
view.setFov(45);
// ...
view.release();                               // the game's camera is back at its next view
```

- It takes the claim **`camera`**: one mod at a time sets the view. Another mod asking gets `ClaimError`, whose `holder`
  names the mod that has it, and the Mods tab shows who holds it and who was refused. Declare `"claims": ["camera"]` in
  `mod.json`, so two camera mods are found to conflict before the game starts instead of when the player presses a key.
- The view is applied where the game builds its view each frame, after its own camera update: culling, the picture and the
  upscaler follow it. The game's camera keeps running underneath (its collision, lock-on and cutscene cameras), so releasing
  the override, or the mod stopping, gives the game's view back at once.
- It applies in cutscenes too: release it there if your mod should not. Its field of view does not (the game's is kept in
  an event, as with the player's own setting).
- A view far from Link shows what the game has loaded there, which may be nothing.
- `setTarget` refuses a point on the eye (less than a centimetre away) and `setPosition` an eye on the target; both refuse
  a point more than 100 km from the world's origin; `setFov` takes 5 to 140 degrees. The handle's
  setters after a release throw `StaleHandleError`.
- With no gameplay camera (the title screen, a load) `override` is a `ContextError`, as is a second `override` from a
  mod that holds one already.

Steer it with your own input: an exclusive `input.pad.intercept` that reads the sticks and cancels the draft keeps the
controller from Link while you fly ([input.md](input.md)), and a `pointer.capture()` gives the mouse while you hold the
camera.

## Pausing the game and hiding the HUD

```js
import { has, NotAvailableError } from "longshot";
import game from "longshot/game";
import { hideGameHud } from "longshot/ui";

const pause = has("game.pause") ? game.pause() : null;
let hud = null;
try { hud = hideGameHud(); } catch (e) { if (!(e instanceof NotAvailableError)) throw e; }
// ... pause?.release(); hud?.release();
```

Both are handles (released by `release()`, a `using` block's end, or the mod's stop), and both need `camera.write`.

- **`game.pause()`** holds the world still: Link, the enemies and every other actor, the effects, the sound and the
  game's timers stop, as in the game's own pause, while the 3D keeps being drawn, your script, your UI and your camera
  override keep running. The game runs again when you release it. Several mods may hold it at once (there is no claim):
  the game runs again when the last is released. It works in play and while the game is already paused (its pause
  menu); on the title screen, while a map loads or in a movie it throws `ContextError`. While it holds,
  `game.state().mode` reads `paused` and game time (`after`) stands still.
- **The game's camera keeps running under the pause**, so `camera.state()` and an override work: take the override
  before or after, either way. The right stick still turns the game's own camera around the still world, unless your
  mod keeps the controller with an exclusive `pad.intercept`, as the example does.
- **`hideGameHud()`** hides everything the game draws in 2D: the hearts, the buttons, the map, and its text boxes and
  menus too (it is the game's 2D layer). Your own UI stays. Counted the same way: the HUD is back when the last hide is
  released. It works anywhere, the title screen included.
- 32 pauses and 32 hides at most, all mods together (`LimitError`).

A game build without them says so: `has("game.pause")` is false and `game.pause()` throws `NotAvailableError`, and so
does `hideGameHud()` (Longshot gives both only on the game build whose pause and layers it knows,
[docs/dev/reference/camera.md](../../../docs/dev/reference/camera.md)). Guard them as above, as the example does, and the photo mode
works there too, flying over a world that goes on.

## Testing a camera mod in the fake game

```js
"P takes the camera": async (game, assert) => {
  game.camera.set({ position: { x: 0, y: 2, z: 5 }, target: { x: 0, y: 2, z: 0 }, fov: 50 });
  game.input.holdKey("P");
  await game.frames(2);
  assert.equal(game.camera.view.overridden, true);
  assert.equal(game.claims.camera, "local/photo-mode");
},
```

`game.camera.set(view)` is the game's camera from then on (`null`: none), `game.camera.view` the view the game would draw.
`game.claimHeldBy("camera", "other/mod")` makes another mod hold the camera. `game.paused` and `game.hudHidden` say
whether the mod holds the game still and its HUD hidden; the fake game, like the game, can do both, and
`game.allowPause(false)` and `game.allowHideHud(false)` make it a game build that cannot (or `new FakeGame({ pausable:
false, hudHidable: false })`). The pause needs the game in play, as in the game: `game.enterMap("Field")` first.
