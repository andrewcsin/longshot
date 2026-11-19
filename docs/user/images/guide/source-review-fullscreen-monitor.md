# Fullscreen monitor guide-image review

The canonical first-view Graphics illustration is recaptured from clean fullscreen-monitor topic
`54d25c79ead4d07e22cdcf5f07e481e19f90f78c`, based on main `e335bd5cb3f0b95cedbfa00ccc407621d333fabb`.
The maintained UI-only helper compiles the real menu, translations and bundled ImGui, renders through SDL2 software
geometry, and loads only bundled Libertinus fonts. The image is 1280×720, English, Medium scale, keyboard prompts,
illustrative Custom defaults and a synthetic 16:9 display. No game, Vulkan device, monitor probe, settings file,
save, private path or game-derived asset is used. This is not an official-binary or gameplay screenshot.

The old a06f7e2e image and final first-view illustration were visually compared, including the Quality preset help,
labels and navigation. Current version text and scrollbar reflect the newer source. The first Graphics
view remains the guide's Quality-preset illustration. The Custom values are examples rather than recommendations.
The PNG is copied unchanged from the helper output. Its caption, compiler-discovered source dependencies and actual
compiler/SDL2/libpng versions are recorded in the manifest. New monitor_choice.h is included in the captured inputs.
The content-derived reviewed revision hashes the sorted path=hash pairs with final newlines, separately from the
exact capture commit. Launcher images, original capture identities and historical reviews are otherwise unchanged.

The PR also carries a matched Screen-section pair: before e335bd5c and after 54d25c79. Both use the helper from
54d25c79, identical defaults and display geometry, with Fullscreen selected and settled scroll at the Screen heading.
The after image shows Fullscreen monitor below Fullscreen, defaulting to Auto (current monitor). All displayed labels
and help come from the maintained source; no text is overpainted. No named monitors are simulated or claimed by these
captures. Actual Windows multi-monitor and Linux single-display behavior is documented separately in the PR.

The original first focused-capture attempt selected Fullscreen without settling its scroll position, leaving that
row offscreen. It is retained only as private failed evidence and is not published. The fixture-only correction
does not change game behavior or the standard first-view Graphics capture.

Offline source/asset checks and rendered website review are recorded in the PR. A successful image hash check
does not establish runtime monitor behavior. Website build failures also present on matching main remain explicitly
separate from guide-image integrity and source review; no unavailable backend or display coverage is claimed.

## Website validation

Longshot image integrity/source review and all 14 screenshot regression tests pass. Focused catalogue integration
checks pass; the complete Graphics test file retains two matching-main fixture failures (HDR Native's negative
case and the old Threaded rendering restart expectation). The normal website build stops on existing multi-row
tested-configuration fragments, whose schema requires one data row per file. Those upstream records are unchanged.

A source-only preview of committed 29267466 excluded exactly four invalid baseline catalogue fragments using the
production validator, retaining 486 valid records. The guide, menu, README and canonical PNG were unchanged in this
private catalogue fixture. Its build generated 20 pages. Six desktop/mobile/light/dark states and eight native
100/125/150/200-percent zoom states passed image loading/hash, overflow, caption, keyboard image-link navigation
and monitor-setting-card checks. Expanded monitor choices were also captured in all six viewport/theme states;
sample desktop/mobile/200-percent images were visually inspected. Owned headless browsers exited normally with
no page-console errors or HTTP 404s; no desktop input, game or user profile was used.

The catalogue-fixture preview is layout evidence, not a passing production build. Its `npm run check` stops on the
existing progress-feed validation failure before reaching the complete Node suite. Neither production guard is
disabled or relaxed by this PR. Those gates and unavailable runtime/backend coverage remain explicit in the PR.

## Retention after rebase onto 8e9cfc3a

Source review at 0aa01320 retains the original 54d25c79 captures and their exact PNG/capture identities.
Compiler preprocessing confirms the same dependency set. The four changed inputs are upscaler_rows.h
(optional DLSS CNN choices), vk_api.h (main-thread timing and appended monitor callbacks, ABI 28), vk_fps.h
(frame-trace declarations) and vk_menu.cpp (DLSS model choices and an Intel compiler hint outside this view).
The illustrated first Graphics view and Screen controls/defaults/help are unchanged. Reviewed-source hashes
advance to the inspected content; no capture, website preview, game build or runtime test is relabeled as new.
The SDL2 retarget correction changes host behavior, not the illustrated menu. The earlier native measurements
remain evidence for their original instrumented e335bd5c base, not fresh FPS measurements of the newer renderer.

## Retention after rebase onto f88e6e3a

Preprocessing adds only `gpu/vk/vk_new.h` and removes no input. The changed existing inputs are
`vk_api.h` (upstream out-of-memory callback and appended ABI-29 monitor callbacks), `vk_internal.h`
(allocation-handler declarations) and `vk_recorder.h` (nothrow-allocation guards using the new header).
These allocation and interface changes do not alter the illustrated menu rows, values or help.
The reviewed-source dependency hashes advance; the original capture revision, fixture and PNG identities
remain unchanged. No new image capture, game build, runtime check or performance measurement is claimed.

## Retention after the performance sample interface (ABI 30)

The only changed input is `gpu/vk/vk_api.h`: `MKWVK_API_VERSION` 30, `perf_info` gains the player pose
outputs, and an appended `perf_tracking` callback turns the opt-in per-second sample on and off. No other
recorded menu input or capture helper calls either. The illustrated first Graphics view, its rows, values and help
are unchanged. The reviewed-source hash advances to the inspected content; the capture revision, fixture and PNG
identities remain unchanged. No new image capture, game build, runtime check or performance measurement is claimed.

## Retention after the perf sample follow-up

The only changed input is `gpu/vk/vk_api.h`, and only in comments: `perf_info`'s comment now gives the pose's order and
units and when `has_pose` is 0, and `perf_tracking`'s says when it is called. No declaration, value or recorded menu
input changes. The illustrated first Graphics view, its rows, values and help are unchanged. The reviewed-source hash
advances to the inspected content; the capture revision, fixture and PNG identities remain unchanged. No new image
capture, game build, runtime check or performance measurement is claimed.

## Retention after #1309 (2026-11-17)

Retained by comparison, not by recapture. `scripts/check_guide_screenshots.py --review-sources` failed on main with seven
changed recorded inputs of `settings-graphics.png`; the last main commit it passed on is `b50f49771` (#1383). The maintained
helper (`scripts/screenshots/capture_menu.py`, main's copy and fixture for every render, so only the source differs)
rendered the Graphics view from `b50f49771`, from `67efc4d3e` (#1309), from `c14641a6f` (#1362 on top of #1309) and from main
`597c5a4e0` (#1464 on top) with the same compiler and libraries, and the pictures were looked at. From `b50f49771` to
`597c5a4e0` the two renderings differ only in a 135 by 14 pixel box of the top banner, the build's version text (976 of
921,600 pixels); no tab, row, value, help text, button prompt or layout differs. The comparison is between renderings, not
against the published PNG:
a render on the current Linux toolchain (clang 23.1.3, SDL2 as sdl2-compat 2.32.74, libpng 1.6.59; the manifest records
clang 23.1.6, SDL2 2.32.10, libpng 1.6.57 for the PNG) differs from the PNG in 60,473 of 921,600 pixels (the version text, the
rows' and the help's edges, the footer's prompts), also when rendered from #1277's own merge commit, so that difference is
not from the changes reviewed here.

The changed recorded inputs: `vk_internal.h` (from #1309: `#include "device_policy.h"`, `Device` gains `driver`, `facts` and
`policy`, a comment loses a switch name; from #1362: `swap_slots`, `kPresentSlotsMax`, `present_slots_for`), `vk_reflex.h`
(#1309: a comment only), and `vk_framegen.h`, `vk_fsr3fi.h` and `vk_texture.h` (#1464: the declarations `framegen_hud_before`,
a `hud_mask` member and `texture_alive`, for FSR 3.1 frame generation's HUD mask), none of which draws anything; `vk_menu.cpp`
and `menu_i18n.h` (#1362: one sentence added to the two values' hints of the Frame pacing row, and to their translations). The
Frame pacing row is on the Debug tab, not on the Graphics tab this image shows. The illustrated first Graphics view, its rows,
values and help are unchanged, and so are the guide's alt text and the steps beside the image.

The dependency list gains the ten headers `device_policy.h` brings in through `vk_internal.h` (`astc_bc_policy.h`,
`device_policy.h`, `fallback_size_policy.h`, `gpu_clock.h`, `mesh_mode.h`, `mirror_budget.h`, `retired_give_back.h`,
`target_pool.h`, `texture_budget.h`, `vram_compact.h`), found by the helper's compiler pass: they were not recorded
because `vk_internal.h` did not include `device_policy.h` before #1309. The reviewed-source hashes and the review revision (the
SHA-256 of the sorted file/hash lines) advance to the inspected content; the capture revision, fixture and PNG identities
remain unchanged. No new image capture, game build, runtime check, website preview or performance measurement is claimed.

## Retention after the control overlay panel, #134, #405, #755, #980, #1556, #1586 and #1590 (2026-11-19)

Retained by comparison, not by recapture. The control overlay panel (#1358) draws a client's short text beside the FPS counter. It changes `fps_stats.h` (the counter's column as functions), `vk_api.h` (the renderer's `overlay_text` hook), `vk_menu.cpp` and `vk_menu.h` (the panel, drawn after the counter), and adds `overlay_panel.h` and `overlay_text.h`, which `vk_menu.cpp` includes. The record of `settings-graphics.png` on main `a433db328` was already behind six sources of its own: `longshot_env.h` (#980), `device_policy.h` (#1586, #1590), `vk_api.h` (#134, #405), `vk_internal.h` (#755, #1586, #1556, #1590), `vk_menu.cpp` (#134, #405, #980) and `vk_recorder.h` (#755); `vk_api.h` and `vk_menu.cpp` are files this branch changes too, so the eight sources are reviewed here together. `scripts/check_guide_screenshots.py --review-sources` printed a line for each of them and passes after this section.

What was compared. The maintained helper (`scripts/screenshots/capture_menu.py`, the copy and fixture of #1501 for both renders, because main's does not link since #1629 and #1501 repairs it; clang 23.1.3, SDL2 2.32.74, libpng 1.6.59) rendered the Graphics view from main `a433db328` and from this branch. The two renderings differ in 1500 of 921,600 pixels, all inside x 1059 to 1260, y 25 to 38: the banner's version text, the build's own `git describe`. No tab, row, value, help sentence, button prompt or scrollbar differs. As in the earlier sections, the comparison is between renderings, not against the published PNG, which main's retention (#405) left at the picture drawn before the NFC tab and the new banner (#1501 recaptures it). The overlay panel draws nothing without a client's text, and the fixture has none.

The helper's compiler pass lists `overlay_panel.h` and `overlay_text.h` as inputs the record lacked, and no longer lists `host/hos_tracy.h`: `vk_recorder.h` includes it only under `#ifdef TRACY_ENABLE`, which the fixture never defines, so the record follows the pass.

- `gpu/vk/compat/longshot_env.h` (#980): no. A new inline `env_on_or(name, def)` beside `env_on`: a switch that reads as on until it is set. No menu label, row, default or help text is in this header.
- `gpu/vk/device_policy.h` (#1586 #1590): no. The device policy: Intel Mesa's own defaults (the equal-depth bias is for Intel's Windows driver alone) and the software matrix multiplies tried on RDNA 4 with AMD's Windows driver. The fixture gives no device and no Graphics row of the picture reads these fields.
- `gpu/vk/fps_stats.h` (#1358): no. The counter's column as functions (`column_height`, `column_width`, `column_box`) and `fit_line` and `footer_width` for its footer, taken out of `draw_fps` so the overlay panel can keep clear of the box the counter fills. The Graphics view draws no FPS counter.
- `gpu/vk/overlay_panel.h`: no. New input: the overlay panel's text store (a lock of its own, never the menu's) and `place`, which puts the panel under or beside the FPS counter, never over it. `vk_menu.cpp` includes it; the panel is drawn only with a client's text, which this view has none of.
- `gpu/vk/overlay_text.h`: no. New input: `overlay_text_clean` and its caps (`OVERLAY_TEXT_MAX`, `OVERLAY_TEXT_LINES`), the rules a client's text is held to, plain C and C++ so the control bridge uses them too. It touches no menu text.
- `gpu/vk/vk_api.h` (#1358 #134 #405): no. `MKWVK_API_VERSION` is 36: `HOS_OPT_VIBRATION` (63) and `HOS_OPT_VIBRATION_STATUS` (64) (#405), five Mods tab functions in `MkwVkHost` with the `MKWVK_CHEAT_*` kinds (#134, version 35), and the renderer's `overlay_text` hook, a call from the control bridge (this pull request, version 36). Nothing a Graphics row reads moves, and the fixture's host is null.
- `gpu/vk/vk_internal.h` (#755 #1586 #1556 #1590): no. Declarations: `is_rdna4`, the `Device` members `subgroup_min` and `max_workgroup_subgroups`, `pins_32` for the 32-lane stages, and `prof_t` as `constinit`. The fixture's `Device` is empty and none of it is drawn.
- `gpu/vk/vk_menu.cpp` (#1358 #134 #405 #980): no. The overlay panel (this pull request): `draw_pilot_panel`, `menu_overlay_text` and the store it reads, drawn after the FPS counter and not while the Insert menu is open, with no Insert menu row; `draw_fps` takes its size and box from `fps_stats.h` and fits its footer lines first. It draws nothing without a client's text. #134: the Mods tab, listed only when `mods_present()` is true, which the fixture's null host never makes it, so the strip stays six tabs. #405: the Controls tab's rumble and haptic rows become Vibration, Vibration strength and Test vibration. #980: the environment switches read through `env_on`. No Graphics row, value, default or help text changes, and the helper's renders of main and of this branch differ in the version text only.
- `gpu/vk/vk_menu.h` (#1358 #405): no. `menu_overlay_text()` (this pull request), `Options::rumble`'s comment (Vibration strength, 25 to 200 percent), `Options::vibration = 0` and `menu_vibration_status_option()` (#405). No Graphics default changes.
- `gpu/vk/vk_recorder.h` (#755): no. The recorder's thread-local arena is reached through a function-local static, `t_arena()`, so its initializer stays with its use under COFF ThinLTO. No menu or Graphics control.
- `host/hos_tracy.h`: no longer an input. `vk_recorder.h` includes it only under `#ifdef TRACY_ENABLE`, which the fixture never defines, so the helper's compiler pass does not list it.

The helper's compiler pass adds `gpu/vk/overlay_panel.h`, `gpu/vk/overlay_text.h` and drops `host/hos_tracy.h`. The reviewed-source hashes and the review revision (the SHA-256 of the sorted file/hash lines) advance to the inspected content; the capture revision, fixture identity and PNG remain unchanged. No new image capture, game build, runtime check or performance measurement is claimed.
