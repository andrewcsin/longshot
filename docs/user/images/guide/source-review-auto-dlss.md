# Graphics guide image: Frame generation's Auto by NVIDIA DLSS FG

Retain `settings-graphics.png` for Frame generation's Auto by NVIDIA DLSS Frame Generation, stacked on #2183. The PNG,
its dimensions and SHA-256, its caption, capture date, version, `captured_source` and capture conditions are unchanged;
no new capture was made.

The change: where NVIDIA DLSS Frame Generation makes the frames through NGX and its 2x fits the display at the game's
frame rate cap, Frame generation's Auto runs it at the highest fixed multiplier the display shows; elsewhere Auto is the
renderer's own, as before. The capture has Frame generation Off, so neither Auto's value nor the Frame generation by row
is pictured, and the help shown is the Quality preset's.

The inputs recorded:

| Source | Why |
|---|---|
| `gpu/vk/menu/framegen.cpp` | Frame generation's value reads `Auto (DLSS FG)` while DLSS-G makes Auto's frames, and its line a second variant for it; the Frame generation by row gains a reason (DLSS FG's 2x past the display) and words its switch's anew. Off's value and line, and every other row, are unchanged |
| `gpu/vk/framegen_rows.h` | Auto's rule (`auto_dlss_multiplier`) and its hold (`auto_settle`), two pure helpers no row calls. The Mode and Fixed Multiplier steps are unchanged |
| `gpu/vk/vk_framegen.h` | declarations of `framegen_auto_dlss_update` and `framegen_auto_dlss_why`, and `framegen_now`'s note |
| `gpu/vk/vk_menu.h` | the declaration of `menu_fps_cap`, which `perf_report.cpp` already used |
| `scripts/screenshots/menu.cpp` (fixture) | stand-ins for `framegen_now` (the row's value, as `framegen_running`) and `framegen_auto_dlss_why` (0) |

`gpu/vk/menu_i18n.h` gains the four new texts' translations and drops the replaced one; it was already among the inputs
`main` changed without a review of this image (see [source-review-2183-22d0d200.md](source-review-2183-22d0d200.md)),
and none of its pictured texts changes. The review revision in `manifest.json` (`sha256:4afea54e...`) is, as in #2183's
reviews, the SHA-256 of the sorted `<path> <sha256>` lines (UTF-8, final newline), for all 146 entries in
`reviewed_source.files`.

`scripts/check_guide_screenshots.py --review-sources` reports the same twelve `REVIEW REQUIRED` inputs for this image as
on #2183's head 9c8dbc08, none changed here.

Rebased since onto #2738, whose review records `gpu/vk/menu_i18n.h`: that file, the review revision and the check's
report at the rebase are in [source-review-auto-dlss-864593a6.md](source-review-auto-dlss-864593a6.md).
