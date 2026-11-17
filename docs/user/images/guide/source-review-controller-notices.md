# Controller notices: guide image review

Review date: 2026-11-15. Compared v3.0.0-rc.5 (`e4d035e9e71a8375964052195727ff87b1845047`) with the controller-notices
change on top of it.

## Decision

Leave the existing guide PNGs and their capture and review fingerprints unchanged for this feature.
`settings-graphics.png` was looked at: it shows the Insert menu's Graphics tab with Quality preset selected and its
help panel. The change adds no row, label, help text, tab or setting to the menu, and moves none.

What the change adds to the recorded sources:

- `gpu/vk/vk_menu.cpp`: a new `draw_pad_notice`, a box at the top of the screen that is drawn only while the host
  hands a controller notice (a low battery, a controller gone or connected), and `menu_record` asking for it; and
  `draw_pad_status`, the controller's name and battery over the game's own pause menu (its System page), drawn only
  while the host says that page is in front and the Insert menu is closed. With no host, as in the UI-only fixture,
  neither draws, and the Graphics tab the guide's image shows has neither.
- `gpu/vk/menu_i18n.h`: the notice's five texts in each language's table. No existing entry changed.
- `gpu/vk/vk_api.h`: `MkwVkPadNotice`, `MkwVkPadStatus`, `MkwVkHost.pad_notice` and `pad_status`, and version 49.

No new guide image is supplied: the guides do not illustrate the notice. The pull request carries its own pictures
of it from the game.

## Existing drift and evidence limits

`scripts/check_guide_screenshots.py --review-sources` reports the same 4 changed Longshot inputs relative to its
recorded review on unmodified v3.0.0-rc.5 and with this change: the files this change touches had already moved.
This note does not certify the older illustration as a fresh rendering of current main, and approves no replacement
fingerprints. Launcher sources were `NOT CHECKED` (no Launcher checkout was supplied);
the change touches none. No fixture rendering, pixel comparison or website render was done.
