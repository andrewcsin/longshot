# Graphics guide image: Frame generation's Auto by NVIDIA DLSS FG rebased onto main 450e63b8

Retain `settings-graphics.png` after rebasing Frame generation's Auto by NVIDIA DLSS FG onto `main` 450e63b8, where
#2738 (and #2183 with it) is merged, with the answer to BeanBot's review (L1 and L2). The PNG, its dimensions and
SHA-256, its caption, capture date, version, `captured_source` and capture conditions are unchanged; no new capture was
made.

The rebase's conflicts were this guide's record and the Settings table of `docs/user/graphics-and-controls.md` (`main`'s
45 fps cap is kept in the Game frame rate cap row). The inputs recorded here are the two this change edits after the
earlier reviews:

| Source | Why |
|---|---|
| `gpu/vk/vk_menu.cpp` | L1: the frame rate cap in effect is published in an atomic under `menu_mu` (`publish_fps_cap`, at `menu_init` and every `menu_tick`) and `menu_fps_cap` reads it. No text, row, value or layout of the page changes; the rest of the file is `main`'s |
| `gpu/vk/vk_framegen.h` | L2: the declaration of `framegen_auto_dlss_keeps` and its comment. Nothing drawn |

The other inputs this change touches keep the fingerprints recorded at the earlier reviews
([source-review-auto-dlss.md](source-review-auto-dlss.md),
[source-review-auto-dlss-864593a6.md](source-review-auto-dlss-864593a6.md)). The review revision in `manifest.json`
(`sha256:3bcc6ae6...`) is, as before, the SHA-256 of the sorted `<path> <sha256>` lines (UTF-8, final newline), for all
147 entries in `reviewed_source.files`.

`scripts/check_guide_screenshots.py --review-sources` reports two `REVIEW REQUIRED` inputs for this image after the
rebase, `gpu/vk/vk_dlssg.h` and `gpu/vk/vk_menu.h`, and `main` 450e63b8 reports the same two (its own changes, among
them the 45 fps cap's comment). They are `main`'s to record, so this rebase leaves their fingerprints as they were.
