# World drawing

> **Preview.** The renderer draws them, and it is tested without the game (the game side's list and its checks, the
> renderer's taking of it and its math, the fake game); not yet seen in a game run. What a run must confirm is at the end
> of this page.

A mod can draw **simple shapes inside the 3D scene**: lines, the outline of a box, a ring on the ground, and billboards (a
picture or a line of text standing at a point and always facing the camera). The renderer draws them after the upscaler
and before the game's HUD, and each pixel is tested against the scene's own depth, so a wall in front of a shape hides it
(or dims it). Debug drawing (hitboxes, triggers, paths), markers over a place or an actor, range rings. This is
`gfx.world` of `longshot/gfx` (the Modding API spec's 10.1), with the permission `gfx.world`.

```js
import gfx from "longshot/gfx";

using ring = gfx.world.circle(link.position, 1.8, { color: "#40c0ff", occlude: "fade" });   // a handle: moved, released
const box = gfx.world.box({ x: -0.6, y: 0, z: -0.6 }, { x: 0.6, y: 1.4, z: 0.6 }, { color: "#ff5040" });
box.follow(enemy.actor);                     // its points are offsets from the actor; the game moves it every frame
const tag = gfx.world.billboard(at, { text: "Chest", size: 0.3, background: "#00000099" });
tag.setText("Opened");
ring.moveTo(link.position);
```

The example mod [debug-hitboxes](../examples/debug-hitboxes) is all of this, with its tests.

## Shapes

| Make | Draws | Primitives |
|---|---|---|
| `gfx.world.line(from, to, style?)` | A line between two points, `style.width` pixels wide at any distance | 1 |
| `gfx.world.box(min, max, style?)` | The 12 edges of a box along the world's axes | 12 |
| `gfx.world.circle(center, radius, style?)` | A ring lying flat (across x and z) around `center` | 48 |
| `gfx.world.billboard(at, options?)` | An image, a text or a square, standing on `at` and facing the camera | 1; a text 1 a byte, and 1 for its background |

Points are `{ x, y, z }` in metres, the game's own axes (as `player.state().position` and `actors` give them).

Each returns a **`WorldShape`**, drawn from the next frame until it is released (`release()`, a `using` block's end) or the
mod stops. Its methods change it from the next frame:

- `moveTo(at)`: a circle's centre or a billboard's point; a line's `from` or a box's `min`, the rest following.
- `setPoints(a, b)`: a line's two ends or a box's two corners.
- `setStyle(style)`: the fields given, the others as they were.
- `setText(text)`: a text billboard's text.
- `follow(actor)`, `unfollow()`: while it follows, its points are **offsets from the actor's position**, and the game moves
  it every frame with no script running. Before the actor is seen, and once it is gone, the shape is not drawn.
- `setVisible(visible)`: hidden, it is not drawn but keeps its place in the limits.

Nothing is sent to the renderer unless something changed: the host makes the frame's list only on a change, while a shape
follows an actor, or when an image becomes ready.

## Style

`WorldStyle`, for lines, boxes and circles; each field may be left out:

| Field | What | Default |
|---|---|---|
| `color` | `"#rrggbb"` or `"#rrggbbaa"` | `#ffcc00` |
| `width` | Pixels at 1080 lines (scaled with the picture), the same near and far: 0.5 to 16 | 2 |
| `occlude` | Where the scene is in front of it: `"hide"` (cut by the wall's edge), `"fade"` (a third of its alpha: seen through walls), `"none"` | `"hide"` |
| `maxDistance` | Not drawn farther from the camera, along its view: 1 to 2,000 metres | 60 |
| `fade` | Faded out over this much before `maxDistance` | a fifth of it |

A billboard's `options` (`BillboardOptions`) have `color`, `occlude`, `maxDistance` and `fade` too, and:

| Field | What | Default |
|---|---|---|
| `image` | A PNG of the mod's folder (`icons/pin.png`; as an `Image`'s `src`: at most 2048 a side; 64 files and 16 MB decoded for the world layer's, apart from the UI's), tinted by `color`, as wide as its shape | none |
| `text` | A line of text in `color`, at most 128 bytes; letters past Latin-1 are drawn as `?` | none |
| `background` | A text's box behind its letters | none |
| `size` | Its height in the world, metres (0.02 to 50): smaller the farther it is | 0.5 |
| `pixels` | Its height on the screen instead, pixels at 1080 lines (4 to 540), at any distance | |

A billboard has an image or a text, not both (make two), and a size or pixels, not both. With neither image nor text it is
a square of its colour: a marker. An image is read and decoded off the game's thread (as the UI's images are): the
billboard is drawn once it is ready.

Shapes are drawn in their own colours, as overlay objects: **the game does not light them** and they cast no shadow.
To look like part of the game, a thing has to be a game actor.

## Where they are drawn

- In the 3D scene only, where the game draws it through its gameplay upscale: not over menus, movies or loading screens.
- After the upscaler (DLSS, FSR, XeSS, the game's own network or Off), at the output's size, so lines and letters stay
  sharp; under the mods' screen effects after the upscale (a colour grade applies to them too) and the game's HUD. Frame
  generation's made frames carry them.
- Tested against the scene's depth pixel by pixel. A line lying on the ground or a billboard standing on it is not hidden
  by the ground under it: a small bias, more far away.
- With `<World>` of `longshot/ui`, a mod's UI can stand in the world too: a whole layout (a name and a health bar) over
  an actor, faded as a whole behind walls ([ui.md, World](ui.md#world-labels-over-the-world)), or, with
  `occlude="depth"`, drawn by this layer in the same pass, after the shapes, as a billboard cut by a wall's edge
  ([ui.md, In the scene](ui.md#in-the-scene-occludedepth)). A billboard of the world layer is a single picture or line of
  text.

## Limits

| Limit | Value | Past it |
|---|---|---|
| Shapes a mod | 2,000 | `LimitError` |
| Primitives a mod | 16,384 (the table above) | `LimitError` |
| Primitives of every mod together, a frame | 65,536 | the rest not drawn, the log says so |

The renderer draws all of them in one pass of its own pipeline. Its cost is a few draws of a few thousand quads: well under
a millisecond of GPU time for what fits in the limits.

## The permission

`gfx.world` is **low**: *Can draw its own shapes and labels in the game's world*. It is drawing only, as data the game
checks and the renderer's own shaders draw: no shader of the mod's runs, and nothing is read back.

## Testing in the fake game

The fake game checks what the game checks at each call. A test reads `game.gfx.world.shapes` (each shape as the mod set
it: `kind`, `a`, `b`, `radius`, `color` as `0xRRGGBBAA`, `width`, `occlude`, `maxDistance`, `fade`, `image`, `text`,
`background`, `size`, `pixels`, `visible`, `follow`) and `game.gfx.world.items()`, the primitives the renderer would
draw this frame (a box as its 12 lines, a shape that follows an actor at the actor's place).

## For contributors

The game side's half is `api::services::gfx` (`game/crates/api/src/services/gfx.rs`: the shapes, their checks and
caps), its frame's list handed to the renderer by `longshot-game::world` (`game_world_draws`), which the renderer copies
into its own primitives at once (`gpu/vk/world_list.h`: a box's 12 edges, a circle's 48 segments, a billboard's image by
its id; the primitives' layout `gpu/vk/mod_world.h`), and draws in `gpu/vk/vk_world_layer.cpp` with its math in
`gpu/vk/world_layer.h` and its shaders `gpu/vk/shaders/world.vert` and `world.frag`. The same pass draws the
World roots of `occlude="depth"` from the atlas the overlays draw them into (`world_labels_*` in
`gpu/vk/vk_world_layer.h`; `gpu/vk/vk_modui.cpp`, `gpu/vk/vk_imgui.h` `offscreen`). The rules are
[architecture: the world layer](../../../docs/dev/reference/architecture.md#the-world-layer). Checked by
`api::services::gfx`'s tests and `tests/test_gfx_world.py`.
`RX_VK_WORLD=0` draws no mod's shapes, for an A/B.

### What a game run must confirm

None of this has been seen in a game run yet. One run with [debug-hitboxes](../examples/debug-hitboxes) in Kokiri Forest,
on the game's own upscale and on DLSS or FSR:

1. **The camera**: the ring lies on the ground around Link and stays there as the camera turns (the scene's view-projection
   from the game's camera block, its jitter taken out: a ring that swims or sits a little off says the matrix or the
   jitter's sign is not the one assumed).
2. **Up**: the marker stands above Link, not below him (the picture's rows from the top, as the game's own draws are).
3. **The depth**: a box behind a wall is dimmed (`fade`) where the wall covers it and whole elsewhere; the ring is not
   hidden by the ground it lies on (the bias), and the depth's model (`world_depth.h`) is the scene's.
4. **The HUD**: hearts and buttons over the shapes; with FSR 3.1 frame interpolation, the shapes in the made frames.
5. **The cost**: the frame time with 32 boxes against none, inside the 2% band; with no shape, nothing (gate 5).

A `<World occlude="depth">` is drawn by this layer too: what a run must confirm of it is in
[ui.md](ui.md#what-a-game-run-must-confirm).
