# Graphics guide image: grass lists source review

Retain `settings-graphics.png` after reviewing the image, its placement in the settings guide, and the source at
`f3196b9963c3160e430c2775d85a3d5095da3f96`. The image shows the first Graphics view with Quality preset selected;
its values are illustrative as the caption says. The new Grass distance row is in the Detail section, below the
pictured rows, and the guide lists its sole available value, Game's. It does not change the selected preset's help.

The eight recorded source changes since the preceding review also include upstream changes on main:

- `menu/fps_counter.cpp` and `menu_i18n.h` update FPS detail text and translations, and add preview-dialog text.
  Neither is visible in the English Graphics view.
- `menu/output.cpp` changes Output resolution help for the live preview; the image selects Quality preset instead.
  The guide describes the preview separately.
- `vk_menu.cpp` adds the preview confirmation and FPS footer behavior; neither is active in this view.
  `vk_menu.h` adds their state and the grass option without changing the pictured options' defaults.
- `rx_nvn.h`, `vk_api.h` and `vk_texture.h` add preview interfaces and backing state, not pictured controls.

The review record now includes the new `menu/grass.cpp` module and `upscale_route.h`, included by `vk_menu.cpp`.
The PNG and its original capture information remain unchanged. This is a source and existing-image review; no new
fixture rendering, pixel comparison, game run or website render was performed. Adding a row below the view can change
the scrollbar's proportions in a fresh capture.
