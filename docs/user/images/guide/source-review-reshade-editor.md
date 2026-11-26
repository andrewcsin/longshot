# Graphics guide image: live ReShade editor and per-area presets

Retain `settings-graphics.png` after adding the live in-game ReShade parameter editor and per-area ReShade presets. The PNG, its dimensions and SHA-256, its caption, capture date, version, `captured_source` and capture conditions are unchanged; no new capture was made.

Visually compared `settings-graphics.png` against the changed menu rows: the captured Graphics viewport ends at **Screen -> Fullscreen**; **HDR**, **Post-processing**, and **GPU and memory** sit below the fold, and the new Controls binding and `reshade_areas` subpage do not appear on the captured Graphics view.

| Source | Change | In the picture? |
|---|---|---|
| `game/game.h` | Declare `game_area_info` and `HOS_KEY_RESHADE_EDITOR` | No |
| `gpu/vk/menu/reshade.cpp`, `reshade.h` | Add **Edit ReShade Parameters** and **Per-area ReShade presets** rows below `Screen`, plus `reshade_areas` subpage and live editor overlay | No |
| `gpu/vk/reshade/fx_builtin.h`, `fx_clarity.h`, `fx_runtime.h` | ReShade runtime types, live parameter metadata, and area-override APIs (stubbed in the UI fixture) | No |
| `gpu/vk/vk_api.h`, `vk_menu.h`, `vk_menu.cpp` | Bump `MKWVK_API_VERSION`, add `reshade_per_area` / `reshade_area_exact`, `TAB_RESHADE_AREAS`, and `Shift+F2` / Controls shortcut handling | No |
| `gpu/vk/menu_i18n.h` | Non-English translations for the editor and per-area UI (fixture uses `opts.menu_lang = 1`, English) | No |
| `scripts/screenshots/menu.cpp` | Game-free no-op stand-ins for the new `mkwvk::reshade` editor and area APIs | No |

The pictured rows (`Quality preset`, `Resolution and upscaling`, `Frame generation and latency`, `Screen -> Fullscreen`), values, help panel, tab strip and footer are unchanged. `scripts/check_guide_screenshots.py --review-sources` passes.
