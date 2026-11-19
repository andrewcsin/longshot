// (longshot) The map editor's mode and panel in the renderer (vk_editor.cpp; docs/map-data.md; HOS_MAP_EDITOR=1). One key (F8)
// turns the editor mode on and off; while it is on the free camera flies, the cursor is free (the host: HOS_OPT_MAP_EDITOR), a
// dot marks every placed object of the map near the camera (the host's snapshot, MkwVkHost.map_acquire) and a panel of Dear ImGui
// windows lists them. With HOS_MAP_EDITOR unset none of this does anything: each entry is one test of a cached flag.
#pragma once

#include <cstdint>

#include "vk_internal.h"

namespace mkwvk {

struct Texture;

namespace editor {

/// HOS_MAP_EDITOR=1 was set for this run (read once)
bool enabled();
/// The editor mode is on now (enabled(), and the key pressed an odd number of times): the host's option HOS_OPT_MAP_EDITOR
bool active();
/// Once a present, before menu_tick: the key, the host's snapshot, the mouse and the typed text for the panel
void tick();
/// The editor mode wants a frame of Dear ImGui this present (menu_record draws one only when something shows)
bool wants_frame();
/// Inside menu_record's ImGui frame: the dots and the panel; w x h the window image's size
void draw(uint32_t w, uint32_t h);
/// Where the picture is shown in the window image (vk_replay.cpp's present_rect), for the dots' pixels
void note_picture(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
/// A draw into a scene-sized target with the vertex stage's uniform buffer 3 at `camera` (vk_draw.cpp, as the temporal upscalers
/// are told): the scene's view-projection, whatever the Upscaler row says. Only while the editor mode is on
void note_scene_draw(const Texture* color0, uint32_t width, uint32_t height, const Texture* depth, uint64_t camera, uint64_t camera_size);

}  // namespace editor
}  // namespace mkwvk
