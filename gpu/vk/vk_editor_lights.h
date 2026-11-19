// (longshot) The map editor's lights, boxes and light windows (vk_editor_lights.cpp), called from vk_editor.cpp's frame. The data is the
// host's snapshot (lighting and models, host version 38), the merge and the edits are vk_editor_light_logic.h's and
// vk_editor_light_edit.h's; this file's code is the state, the windows and the drawing. EVERYTHING IS DRAWN THROUGH DEAR IMGUI'S DRAW LISTS
// AND WIDGETS: nothing here records a Vulkan command. With HOS_MAP_EDITOR unset nothing here is called, and nothing is allocated before the
// first snapshot of an editor session.
#pragma once

#include <cstdint>
#include <string>

#include "map_editor.h"
#include "vk_editor_geom.h"
#include "vk_present_rect.h"

struct MkwVkMapSnapshot;

namespace mkwvk::map_editor {
struct SceneEdits;
}

namespace mkwvk::editor::lights {

/// What a frame needs of the camera and the picture (vk_editor.cpp's Frame and panel)
struct View {
    map_editor::Mat4 view_proj;   // calibrated
    map_editor::Vec3 eye;
    bool have_eye = false;        // the scene's camera is fresh and its eye known
    PresentRect rect = {0, 0, 0, 0};
    map_editor::DepthConvention conv;
    float marker_distance = 60;
    float picture_w = 1280, picture_h = 720;
    bool cursor = false;          // the mouse is over the picture
    float cursor_x = -1, cursor_y = -1;
    bool fine = false;            // the modifier key of the move handle's fine mode is held
};

/// The editor's save, called before "Reload this map" (the reload shows what the file holds)
void set_save_hook(void (*save)());
/// A new map's snapshot (NULL: none): the lights are flattened and merged with `edits` (the scene's file content; the pointer stays valid
/// until the next call), `changed` is called after every edit of them
void on_snapshot(const MkwVkMapSnapshot* s, map_editor::SceneEdits* edits, void (*changed)());
/// Once a present with a camera (the tick of a scripted run, and the drawn frame): this frame's markers
void frame(const View& v);
/// The markers, outlines and boxes, on the background draw list (under the windows)
void draw_markers(const View& v, bool has_selected_object, uint64_t selected_object);
/// The tabs of the panel (vk_editor.cpp draws the panel and its other tabs): the Lights tab (the marker switches, the lists by source, and below them
/// the selected light's fields), the Scene tab (the ambient, the environment, the fog volumes) and, in the Selection tab, the selected object's
/// materials, bones and the light to add; u the interface's scale
void draw_lights_tab(float u);
void draw_scene_tab();
void draw_object_tab(float u, bool has_selected_object, uint64_t selected_object);
/// Every choice of what the files do not say (the rotation order and sign, the rectangles' extents and normal) and how the boxes are drawn
void draw_calibration();
/// A light was selected since the last ask (then the panel shows the Lights tab, with the row scrolled into view)
bool take_light_selected();
/// The tab the `tab` verb asks the panel for (the Tab order of vk_editor.cpp: map, selection, lights, scene, calibration), once; -1 for none
int take_tab_request();
/// The panel's key: hides and shows it (also the `windows` verb)
void toggle_windows();
/// The labels of a frame, nearest first: begin_labels once a frame, then claim_label before each label drawn; false: it would overlap one placed
/// already, leave it out (its dot stays). `force` places it anyway (the selected one)
void begin_labels();
bool claim_label(float x, float y, const char* text, bool force = false);
/// The move handle: a left press at a pixel that takes an arrow of the selected light begins a drag (true: the press is taken); each frame while
/// the button is held, gizmo_update moves the light along the arrow; letting go ends the drag. The script verb `drag` goes through the same two
bool gizmo_press(float x, float y, const View& v);
void gizmo_update(const View& v, bool held);
/// After every window of the frame: their rectangles, so the next frame's markers and labels keep out from under them
void end_frame();
/// A marker or label at this window pixel would be under a window of the editor
bool covered(float x, float y);
/// The windows are shown (a scripted run hides them for its pictures: the `windows off` verb)
bool windows_visible();

struct Click {
    bool light = false;          // a light marker was taken: the light is selected
    bool object = false;         // an object's body was taken: `hash`
    uint64_t hash = 0;
};
/// A click on the picture that no object's dot took: the nearest light marker, else an object whose box the ray through the pixel enters from
/// outside: the nearest, the smaller of equals, and the same place again steps to the next behind it (click-through). Neither: the light
/// selection is cleared
Click click(float x, float y, const View& v);

/// RX_VK_EDITOR_SCRIPT's light verbs (vk_editor_verbs.h). true when `verb` is one of them (it was run, or logged why not)
bool script_verb(const std::string& verb, const std::string& args, bool has_selected_object, uint64_t selected_object);
/// The clicked point: the depth pick's (exact), or the ray's hit on a box (approximate; set by a click on an object). false: none yet
void set_pick(const float p[3], bool exact);
bool pick(float p[3], bool* exact);
/// A depth pick arrived at this window pixel (surface false: the sky): for a `depth-actor` check, the log says whether the point is inside that box
void depth_arrived(float x, float y, bool surface, const float point[3]);
/// The object a depth point belongs to: the smallest of the objects' shape boxes that holds it (5 cm of slack), else the nearest within 30 cm.
/// `shape` names the box (or says the model's bound was used). false: nothing near the point
bool object_at_point(const float p[3], uint64_t* hash, std::string* actor, bool* inside, float* distance, std::string* shape);
/// A click on the sky (no depth point): a see-through surface (water at the horizon) under it, else false
bool object_at_cursor(float x, float y, uint64_t* hash, std::string* actor, float* distance, std::string* shape);
/// The hover by the depth point: the window pixel the cursor (or a scripted hover) is at, once, when it has moved since the last one handed out and the
/// cursor is over the picture; and the read's answer (surface false: the sky, so the ray rule is what the hover shows)
bool take_hover_pixel(float* x, float* y);
void hover_depth(bool surface, const float point[3]);
/// The actor the last click's ray rule took (empty: none), for the pick table in the log
const char* ray_actor();
/// A depth pick the `depth-actor` verb asks for, once (vk_editor.cpp asks for it, as a click does)
bool take_pending_depth(float* x, float* y);
/// "Add a light at the clicked point" (in the world, or fixed to the object whose box holds it) and "Move the selected light to the next click"
void draw_pick_actions();
/// A mouse click the `ui-click` verb asks for, at a window position of the panel (ImGui coordinates), once: vk_editor.cpp feeds it to ImGui as the mouse
bool take_pending_ui_click(float* x, float* y);
/// A click the `click-actor` verb asks for, once (vk_editor.cpp makes it, as a mouse click would be)
bool take_pending_click(float* x, float* y);
/// The object the `glow` verb chose, once (vk_editor.cpp selects it)
uint64_t take_glow_choice();
/// The panel's View switches (what the game's own data shows in the picture) and the selection's card (name, surface, the two actions)
void draw_view_switches();
/// The filters (vk_editor_filter.h), editor only: the Advanced tab's group, the line saying what is hidden ("" when nothing), whether object `index` of the snapshot is shown,
/// and the buttons that walk through the glowing surfaces (*hash: the object chosen, 0 when no button was pressed: the caller selects it)
void draw_filters();
std::string filter_summary();
bool object_index_shown(uint32_t index);
void draw_glow_buttons(uint64_t* hash);
void draw_card(float u, uint64_t object);
/// The surface a click selected (an object's material: the shape the depth point was in), cleared with the selection
void note_surface(uint64_t object, int shape, const float point[3]);
void clear_surface();
/// The selection cleared (Escape)
void clear_selection();
/// An object was selected: the light selection is dropped (the two are not selected together)
void deselect_light();
/// A flight asked for by a click on a row of a list or the F key: what to frame
struct FrameRequest {
    enum Kind { kNone, kObject, kLight, kSurface } kind = kNone;
    uint64_t hash = 0;
    std::string id;
    int shape = -1;
};
bool take_frame_request(FrameRequest* out);
void request_frame_object(uint64_t hash);
void request_frame_selection(bool has_selected_object, uint64_t selected_object);
/// The world box and the framing numbers of a request (min_distance, fill) and its centre and name; false when the thing is not there
bool frame_target(const FrameRequest& r, editor_geom::Obb* box, float* min_distance, float fill_out[1], float centre[3], std::string* name);
/// The `report` verb's lines about lights
void report(bool has_selected_object, uint64_t selected_object);

}  // namespace mkwvk::editor::lights
