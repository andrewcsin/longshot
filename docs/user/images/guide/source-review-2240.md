# Graphics guide image: source review for #2240 (the render thread kept to its core)

Retain `settings-graphics.png` after reviewing the one recorded UI-source input that #2240 (`RX_VK_RT_HOME`: the render
thread kept to its core on Windows, with a guard) changes since the review at `main` 68ab0bc7. The PNG, its dimensions and
SHA-256, its caption, capture date, version, `captured_source` and capture conditions are unchanged; no new capture was
made.

`python -I -B scripts/check_guide_screenshots.py --review-sources` flagged it:

| Source | Change | In the picture? |
|---|---|---|
| `gpu/vk/vk_fps.h` | Three declarations for the render thread's own waits (`fps_rt_wait_sum`, `fps_rt_waited` and its form by kind), which `gpu/vk/vk_replay.cpp`'s guard reads, and a `lane` field in `FpsRtWait` (whether a wait is timed for the FPS counter's render lane) | No |

`gpu/vk/vk_menu.cpp` includes `vk_fps.h` for the FPS counter's levels and numbers; none of the menu's sources, its modules
(`gpu/vk/menu/`, `menu_model.cpp`) or the fixture (`scripts/screenshots/menu.cpp`) names the new declarations or constructs
an `FpsRtWait`, and the change adds no row, label, help text or value. The FPS counter's lines are unchanged.

The pictured rows, values, help, tab strip and footer stay as the earlier reviews found them. The reviewed revision is now
#2240's commit 7fa6bfe5 (`7fa6bfe54e81ff5500d83bb4716b540b7651538d`, whose `vk_fps.h` later commits of the branch keep), and
`scripts/check_guide_screenshots.py --review-sources` passes. No fresh rendering, pixel comparison or capture is claimed.
