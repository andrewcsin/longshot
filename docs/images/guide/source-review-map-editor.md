# Map editor: guide image review

The map editor's editor mode and panel against the guide's images.

## Decision

Leave the existing guide PNGs and their capture/review fingerprints unchanged for this topic. The maintained
`settings-graphics.png` shows the Graphics tab with Quality preset selected and its help; the map editor adds nothing
to it.

The menu code changes in two places only, both in `menu_record` (`gpu/vk/vk_menu.cpp`): the early exit that draws nothing
also asks `editor::wants_frame()`, and `editor::draw(w, h)` runs after the FPS counter inside the same ImGui frame. Both
are false and cost one cached flag unless `HOS_MAP_EDITOR=1` is set and the editor key (F8) was pressed, so no row, label,
help text, default, tab or navigation of the Insert menu changes. `gpu/vk/vk_api.h` gains `MKWVK_API_VERSION` 36 to 46 (appended host members) and the option id `HOS_OPT_MAP_EDITOR` (100): none is a menu control. The map editor's own panel is a
developer tool behind an environment switch and is not part of the player's guide; it has no guide illustration.

No new screenshot is supplied. The reviewed-source hashes in `manifest.json` are left as recorded: the other sources they
list that changed since the recorded review are not part of this topic, and refreshing the hashes is a human review of
them, not of this change.
