# Widescreen UI (`system/widescreen`)

A system mod.

The game on a wide or ultrawide screen: its picture at the screen's shape, the HUD laid out for it, the menus kept in
the middle 16:9 or extended to the screen's edges, movies and their sides, the pause menu's background and the area
title card reaching the picture's sides. While it is off, the game is drawn as it shipped.

## Settings and keys

Graphics tab:
- `ultrawide_menus` (choice: Full width, Centred with blurred sides, Centred with black bars, Extended; Centred, blurred
  sides).
- `hud_layout` (choice: Screen's edges, Middle 16:9, Custom; Screen's edges).
- Custom placement: `hud_health_x`/`_y`/`_scale`, `hud_buttons_x`/`_y`/`_scale`, `hud_minimap_x`/`_y`/`_scale`
  (offsets 0, scales 100), and `reset_hud_placement`.

The HUD toggle's key reaches it through the host.

## API and permissions

A Rust system mod. Under **`hooks.unsafe`** it handles its own sites, which change the game's sizes, ratios and UI
panes. The host reaches it through `game.h` at its start (`set_picture`), each present, the HUD screens' update and the
HUD toggle.

## Sites and hooks

Its own sites (`sites.toml`): the `wide.*` sites (output and scene sizes, camera and projection ratios, clearance, HUD, bubble, movie, save picture) and the `ui.*` sites (panes' dirtiness, parents, placement and size, picture constants and draw, layout built).

## Testing

```sh
cargo test -p sysmod-widescreen
Longshot.exe mod check game/mods/widescreen
```

## Why it is built in

It replaces `host/oot_wide_sites.c`, `host/hos_wide_ui.c` and the widescreen part of `host/hos_main.c`, and the host calls into it each present.
