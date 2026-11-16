# Graphics guide image: replacement from 5e0891c1

Review date: 2026-11-15. Replace the former b2911d33 Graphics illustration with the existing UI-only capture from
`5e0891c1e132855dc0898b199109629d1aecef73` (`feat/audio-output-selector`), based on main
`aa95d35f3d021b27328b6d68109666a46c340aee`. This record supersedes the e9bed614 retention decision for the current
PNG; the older review records remain historical. No new capture build or game launch was performed for this refresh.

## Visible comparison

The former image's Quality preset help said presets set memory limits and that a VRAM budget row kept its value.
Current main removed that row and those statements. The replacement shows the current scaling-only description
and Custom hint. It preserves the pictured controls, selected Quality preset, Graphics/Audio/Gameplay/Controls/Debug
tabs and keyboard navigation. The existing main aa95d35f and topic 5e0891c1 captures were inspected at full size:
the pictured Graphics layout and wording match, apart from their source-version banners. Row borders, scrollbar and
text wrapping can differ from the older illustration; no pixel-equivalence or live Vulkan equivalence is claimed.

The replacement is readable without clipped help or overlapping controls. No personal device names, private paths,
game assets, extracted fonts or save data are visible. The canonical guide's alt text still describes the image;
its caption now names 5e0891c1 and Linux/WSL2 and retains the illustrative-Custom-values warning. The README's Audio
reference already documents Output device, Speaker layout and the moved Microphone row. No additional canonical
Audio gallery is introduced; the separate before/after Audio captures remain PR evidence.

## Source and fixture review

The previous source guard flagged 14 recorded source inputs and one changed fixture. Changes since reviewed e9bed614
include scaling-only preset help/translations and removal of the VRAM-budget option; persistent GPU selection;
the host settings-path callback; HDR/upscaler/frame-generation interfaces; startup-progress text; and recorder/work
declarations. The audio topic adds playback selection, API callbacks and related translations. These differences
are covered by the new capture rather than retaining old help text under fresh hashes.

The compiler-derived input set now contains 61 repository files. It adds `gpu/vk/gpu_choice.h` (persistent GPU
identity) and `host/audio_output_devices.h` (playback identity and buffer-size contracts) to the previous 59-file
review set. All 61 input hashes and both fixture hashes were verified against the local source before replacement.
The manifest records these exact capture inputs in both captured_source and reviewed_source.

`scripts/screenshots/menu.cpp` adds an empty `std::vector<gpu_choice::Card>` and an `options_path()` stub that aborts
if called. These satisfy newer interfaces without probing GPUs or reading/writing player settings. The helper
`capture_menu.py` is unchanged. The original capture passed its clean/tracked-input guard; the subsequent test-record
documentation files are not capture inputs.

## Capture provenance and limits

- Captured on 2026-11-15 from version `nightly-178-e090cc48-12-g5e0891c1`.
- PNG: 1280x720, SHA-256 `1f79bc956c076b2b65b4f5cf96fffbf3abe1f4074143679eba7bd01b9427d5d7`.
- WSL2 Ubuntu 24.04.5; English, Medium menu, explicit 16:9, compiled defaults and no saved options; solid background,
  null host, zero-initialized device capabilities, no GPU SDK capabilities; bundled Libertinus fonts only.
- SDL2 software renderer 2.30.0, libpng 1.6.43 and Ubuntu G++ 13.3.0. The capture-only compiler adapter adds
  `-D_Static_assert=static_assert`, preserving C header assertions in C++ compilation; it otherwise forwards compiler
  arguments. Its hash and exact adjustment are recorded in the manifest. No compiler adapter is required for PNG use.

This replacement reuses the previously generated image byte-for-byte. The original capture metadata and detailed
logs remain local; the manifest preserves the source, fixture, image and toolchain evidence without personal paths.
The six Launcher entries are unchanged and their external UI sources remain NOT CHECKED in this review.
Offline validation after replacement passed: `scripts/check_guide_screenshots.py --review-sources` validates all
seven PNGs, all 61 local Graphics source inputs and both fixture hashes; external Launcher sources remain explicitly
NOT CHECKED. `tests/test_guide_screenshots.py` passes all 14 tests, and `git diff --check` passes.

Subsequent website validation on 2026-11-15: Astro built 16 pages in 3m 54s. Headless Edge 157.0.4341.60 screenshots
were inspected at 1440x1000, 390x844 and 360x800 in light and dark themes. The image and caption fit without horizontal
page overflow; the served image hash matches this capture. Tab/Enter opens the full-size image; no page-console
errors or local HTTP 404s were recorded. The isolated browser closed normally. These are headless results, not physical
mobile or screen-reader validation. A subsequent native browser-zoom inspection on 2026-11-15 verified 100%, 125%,
150% and 200% in both themes through the browser tabs API, with matching devicePixelRatio and visualViewport.scale
remaining 1. Eight image-area views and two scrolled 200% caption views fit without horizontal page overflow; normal
vertical scrolling exposes the full caption at 200%. Tab/Enter opens the full-size image and no page-console or local
404 errors were recorded. The isolated headless browser closed normally; no rebuild or desktop control was used.
Website unit tests after the audio-label fixture corrections report
75 passed and 1 failed on both topic and clean pinned main aa95d35f: the shared HDR negative-control fixture remains
unchanged. The generated-site check still rejects four live progress-feed wording entries; those are deferred.
No fully passing website gate is claimed. No installed game, settings, saves or Defender configuration is changed.
