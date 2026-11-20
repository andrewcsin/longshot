# Minimap

A small map on the HUD (bottom right): Link in the middle, the enemies around him as red dots and the other actors as
grey ones, north up, within 30 metres. Under it a badge, the mod's own picture, with how many enemies are near, and an
icon.

What it shows:

- `<Canvas onDraw>` ([Mods' UI](../../../docs/modding/ui.md#free-drawing-canvas)): a circle, a line, a text and a path
  drawn in the canvas's own virtual px, one dot a circle;
- drawing again only when something moved: `useGame` returns the dots already placed (rounded to the pixel) with an
  equality of its own, so the Canvas renders, and its draw list is sent, only when a dot moved by a pixel or more;
- `<Image src="images/badge.png">`: a PNG of the mod's folder, decoded by the game, 32 px wide (its height in proportion);
- `<Icon name>`: one of the built-in icons, "check" or "warning".

Its permissions: `actors.read` for the actors, `state.read` for Link's position (and `useGame`), `ui.hud` for the HUD.

Its tests ([test/minimap.test.js](test/minimap.test.js)) place Link and actors and read the draw list with the fake
game's `game.ui.canvas()` and the badge with `game.ui.image()`. Run them from the root of a Longshot checkout (Node 22
or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/minimap
```

`images/badge.png` is made for this example (a gold disc and a star, 48 x 48): no game art.
