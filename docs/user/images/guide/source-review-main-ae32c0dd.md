# Graphics guide image: retained at main ae32c0dd

Retain `settings-graphics.png` at `main` ae32c0dd. The PNG, its dimensions and SHA-256, its caption, capture date,
version, `captured_source` and capture conditions are unchanged; no new capture was made.

After the last review (`main` a436f642, #2183, [source-review-2183-cb0a2763.md](source-review-2183-cb0a2763.md)), four
merged changes edited three of the image's recorded inputs without recording them, so
`scripts/check_guide_screenshots.py --review-sources` reports `REVIEW REQUIRED` for all three on `main` ae32c0dd.
Each change was compared with the reviewed source:

| Source | Change | What it changes |
|---|---|---|
| `gpu/vk/device_policy.h` | #2836 (53ab0ceb), RX_VK_CHECKPOINTS off by default | The comment on the `nv_checkpoints` field: the NVIDIA draw markers are off unless the switch asks. No field, rule or log line changes. |
| `gpu/vk/vk_internal.h` | #2860 (c18c0011), async chunk submits | `replay_flush_upload`'s declaration takes its command buffer by reference, with its comment. |
| `gpu/vk/vk_texture.h` | #2789 (9b342b46), an evicted texture's write-back waits for nothing | A `retiring` field in `Texture` (evict_retire.h). |
| `gpu/vk/vk_texture.h` | #2810 (3b18a4a9), SIEVE texture eviction | A `sieve_visited` field in `Texture`. |

All four are renderer code: no menu row reads them, no `#include` is added or removed, and no row, label, value, help
text, tab or footer on the pictured Graphics page changes. The other 144 inputs keep their recorded fingerprints, which
match `main` ae32c0dd.

The fingerprints recorded are those of `main` ae32c0dd's blobs (LF), and `reviewed_source.revision` is that commit.
No fresh rendering, pixel comparison or capture is claimed: these changes do not reach the menu's drawing, so a
render was not needed to retain the image. The fixture's Linux smoke check (`scripts/screenshots/check_menu_capture.py`)
was not run here.

`scripts/check_guide_screenshots.py --review-sources` reports no `REVIEW REQUIRED` input for this image after the
change; `main` ae32c0dd reports the three above.
