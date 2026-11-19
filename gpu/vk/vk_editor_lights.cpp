// (longshot) The map editor's lights, boxes and light windows (vk_editor_lights.h). Drawn only with Dear ImGui's draw lists and widgets; nothing
// here records a Vulkan command. The state belongs to the presenting thread (vk_editor.cpp's tick and draw run there).
#include "vk_editor_lights.h"

#include <algorithm>
#include <cfloat>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "vk_api.h"
#include "vk_editor_depth.h"
#include "vk_editor_gizmo.h"
#include "vk_editor_light_edit.h"
#include "vk_editor_live_logic.h"
#include "longshot_env.h"
#include "vk_editor_card_text.h"
#include "vk_editor_emitters.h"
#include "vk_editor_layout.h"
#include "vk_editor_filter.h"
#include "vk_editor_light_scale.h"
#include "vk_editor_fly.h"
#include "vk_editor_seethrough.h"
#include "vk_editor_surface_draw.h"
#include "../../host/map_lights_names.h"   // (the lights' names in the game: shared with the feed)
#include "vk_editor_snapshot.h"
#include "vk_internal.h"

namespace mkwvk::editor::lights {
namespace {

namespace ell = editor_lights;
namespace eg = editor_geom;
namespace me = map_editor;
namespace ef = editor_filter;
namespace els = editor_light_scale;
namespace ee = editor_emitters;
namespace ect = editor_card_text;
namespace elay = editor_layout;
namespace ist = editor_seethrough;

constexpr int kMaxLabels = 24;
constexpr size_t kMaxBoxes = 300;
constexpr float kPointSlack = 0.05f;       // metres: a depth point this far outside a shape box still belongs to it
constexpr float kPointTolerance = 0.30f;   // metres: with no box holding it, the nearest one within this takes it
constexpr float kDefaultBoxMaxSide = 6.0f;    // metres: the boxes of the objects near skip longer ones (interiors, the ground)
constexpr float kHandlePixels = 10.0f;        // how near the mouse must be to an arrow to take it

/// One connected piece that a mark may cover: its facts and its outline in the world (the mesh reader's boundary edges)
struct PieceRec {
    ee::Surface s;
    std::vector<float> segs;   // 6 floats a segment
};

struct State {
    const MkwVkMapSnapshot* snap = nullptr;
    me::SceneEdits* edits = nullptr;
    void (*changed)() = nullptr;
    std::vector<ell::GameLight> game;
    ell::ObjectTable objects;
    std::vector<ell::ResolvedLight> merged;
    ell::MergeReport report;
    bool stale = true;   // the merged list is to be made again (an edit, a calibration, a new snapshot)

    // calibration: what the files do not say
    eg::RotationConv rot;
    eg::RectConv rect;
    bool logged_cal = false;
    eg::RotationConv logged_rot;
    eg::RectConv logged_rect;

    // what is shown
    bool kinds_on[ell::kSources] = {false, false, false, false, false, true};   // (clean by default: only the user's own lights have markers; the game's are switched on in View)
    bool boxes_near = false;
    float box_distance = 20.0f;   // the boxes of the objects within this many metres (and the marker distance) are drawn
    struct RtMark {   // the emissive mark whose helper lines are drawn: the one last drawn open in the panel or set by a verb
        bool valid = false;
        uint64_t object = 0;
        std::string material;
    } rt_mark;
    std::string rt_note;   // what the helper drawing could not do (no sun known), for the panel
    float reload_rect[4] = {0, 0, 0, 0};   // the "Reload this map" button as last drawn (ImGui coordinates; zero width: not drawn)
    bool ui_click_pending = false;
    float ui_click_x = 0, ui_click_y = 0;
    // the surface selected by a click (an object's material: the shape the depth point was in), the rows' hover, and the flight asked for
    struct Surface { bool valid = false; uint64_t object = 0; int shape = -1; std::string material; } surf;
    uint64_t row_hover_object = 0;
    std::string row_hover_material, row_hover_light;
    int hover_shape = -1;
    eg::V hover_point;   // the depth point the hover is at
    FrameRequest frame_req;
    // the surfaces (host/map_editor_surface.c): the piece under the cursor, the piece clicked, and what the chosen scope covers
    MkwVkSurface hover_surf;
    bool hover_surf_have = false;
    MkwVkSurface sel_surf;
    bool sel_have = false;
    int scope = 0;                           // 0 this piece, 1 all of this material on this object, 2 every object of this kind, 3 this shape, 4 this sub-object (node) of the object
    std::vector<int> scope_slots;            // scope 4: the shapes (slots) of the node
    std::string scope_node;
    // the filters (vk_editor_filter.h): editor only, never written to the file
    ef::Filters filters;
    bool filters_stale = true;               // the hidden count is made again
    uint32_t hidden_objects = 0, total_objects = 0, hidden_surfaces = 0;
    int glow_at = -1;                        // next/previous glowing surface: where the walk stands
    // the marks expanded: every piece a mark covers, built once when the marks or the loaded objects change (a few milliseconds a frame), only projected per frame
    struct EmitState {
        std::string sig;
        size_t objects_seen = 0;
        std::vector<ee::Mark> marks;
        std::vector<std::pair<uint32_t, int>> todo;   // (object, shape slot) still to be read from the mesh reader
        size_t todo_at = 0, capped = 0;
        std::vector<PieceRec> pieces;
        ee::Expansion exp;
        std::unordered_set<std::string> cast_shapes;   // "hash|slot" of the shapes that have a piece casting light
        bool done = true;
        int hover_mark = -1;                           // a row's hover: that mark's pieces are outlined brighter
        int open_mark = -1;                            // "Edit how it casts light": the mark whose values the card shows
    } emit;
    ist::Cycle st_cycle;       // clicks at one place step through the see-through surfaces in front of the solid one, then the solid one
    std::string hover_see;     // the tag's words for a see-through hover
    std::string hover_why;     // why the hover is a box and not a piece: the true reason
    float last_click_x = -1, last_click_y = -1;   // the last click (the cycle's place)
    bool show_casters = true;   // View: "Surfaces that cast light" outlined in the picture
    bool cast_open = false;                  // the cast-light steps are open (How much, Light)
    float draft_strength = 1.0f, draft_colour[3] = {1, 1, 1};   // the mark not made yet
    bool draft_use_colour = false;
    bool exclude_pending = false;            // the exclude-piece verb: the card's "Exclude this piece" at its next draw
    bool cast_pending = false;               // the cast-light verb: the card's button is pressed at its next draw
    uint64_t glow_hash = 0;                  // the object the glow verb chose (vk_editor.cpp selects it)
    std::vector<int> row_hover_slots;        // the tree's hovered node or shape: the shapes (slots) tinted
    uint64_t row_hover_slots_object = 0;
    std::vector<MkwVkSurface> scope_surfs;   // scope 1 and 2: the whole shapes of the material on the selected object
    std::string scope_key;
    bool show_rt = false;            // the show-rt verb: the Ray tracing group is opened and scrolled to at its next draw
    void (*save_hook)() = nullptr;   // vk_editor.cpp's save, called before a map reload (what is saved is what the reload shows)
    editor_live::Sync live;       // which game object stands for which light, and each light's state (vk_editor_live_logic.h)
    std::string live_scene;
    bool live_logged_off = false;
    std::string ray_actor;                     // the actor the last click's ray rule took
    float box_max_side = kDefaultBoxMaxSide;   // ... unless their longest side is over this
    bool windows_hidden = false;
    ell::LabelPlacer labels;
    eg::ClickCycle cycle;
    // the hover by the depth point (vk_editor.cpp asks for one read at a time, only when the cursor has moved)
    bool hover_want = false, hover_asked = false;
    float hover_wx = 0, hover_wy = 0, hover_ax = 0, hover_ay = 0;
    enum class HoverResult { kNone, kOwner, kNoDepth } hover_result = HoverResult::kNone;   // kNone: no read yet; kNoDepth: the sky or no depth: the ray rule
    eg::Obb hover_box;
    uint32_t hover_object = 0;
    bool hover_fake = false;   // the `hover` verb: the cursor taken to be at this pixel
    float hover_x = 0, hover_y = 0;
    bool light_selected = false;   // a light was selected since the panel last asked: it shows the Lights tab
    bool scroll_pending = false;   // ... and its row is to be scrolled into view
    int tab_request = -1;          // the `tab` verb: the panel's tab to show
    // the clicked point: the depth pick's (exact), or the ray's hit on a box (approximate)
    bool pick_has = false, pick_exact = false;
    float pick_point[3] = {0, 0, 0};
    bool move_next_click = false;   // "Move to the next click": the selected light goes to the next click's point
    bool refine_pending = false;    // ... moved to an approximate point: the exact one, when it comes, replaces it
    std::string refine_id;
    ell::Source refine_source = ell::Source::kUser;
    bool depth_actor_on = false;    // the `depth-actor` verb: the box the pick is checked against
    uint64_t depth_actor_hash = 0;
    bool depth_pending = false;     // ... and the pixel for vk_editor.cpp to ask the depth at
    float depth_x = 0, depth_y = 0;
    bool click_pending = false;    // the `click-actor` verb: a click for vk_editor.cpp to make
    float click_x = 0, click_y = 0;
    // the move handle
    bool gizmo_frame = false;      // the arrows follow the fixing frame's axes, not the world's
    eg::V drag_origin;             // where the handle was at the press
    eg::V drag_start_local;        // the light's offset in its frame at the press
    int drag_axis = 0;
    bool drag_framed = false;      // the light's frame is an object's or a bone's (else its values are the world's)
    eg::Pose drag_pose;
    bool drag_has_bone = false;
    float drag_bone[12] = {0};
    eg::V drag_axes[3];            // the arrows' directions at the press
    float drag_distance = 0;
    bool drag_moved = false;
    editor_gizmo::DragSession drag;
    char filter[64] = "";
    char bone_filter[64] = "";
    char tree_filter[64] = "";
    float exposure = els::kDefaultExposure;   // the light block's exposure scale as the module last read it (a new light's intensity and every "reaches N m" use it)
    bool have_exposure = false;
    int exposure_tick = 0;
    bool edit_pending = false;   // a drag is under way: its one log line comes when it ends
    std::string edit_what, edit_id;
    uint32_t surf_stamp = 0;   // new with every surface clicked: the tree opens its path to it once
    std::string bone_pick;     // the bone "Add a light here" puts the light on ("": the object)
    int add_kind = 0;          // me::LightKind of the light to add
    bool has_sel = false;      // the selected light, by its identity
    ell::Source sel_source = ell::Source::kPlaced;
    std::string sel_id;

    // the last frame
    View view;
    std::vector<ell::LightMarker> markers;
    ell::LightMarkerCounts counts;
    uint32_t drawn[ell::kSources] = {0, 0, 0, 0, 0, 0};   // markers drawn after the windows' cover
    uint32_t boxes_drawn = 0;
    std::vector<ell::ScreenRect> windows;
} S;

constexpr ImU32 kColours[ell::kSources] = {IM_COL32(255, 220, 60, 255), IM_COL32(255, 140, 40, 255), IM_COL32(120, 200, 255, 255),
                                           IM_COL32(90, 140, 255, 255), IM_COL32(210, 120, 255, 255), IM_COL32(80, 255, 190, 255)};
constexpr ImU32 kEdited = IM_COL32(255, 90, 220, 255);

ImU32 faded(ImU32 c, int alpha) { return (c & 0x00FFFFFFu) | ((ImU32)alpha << 24); }

void log_cal_if_changed() {
    const bool same = S.logged_cal && S.rot.order == S.logged_rot.order && S.rot.negate == S.logged_rot.negate && S.rect.whole_extent == S.logged_rect.whole_extent &&
                      S.rect.flip_normal == S.logged_rect.flip_normal;
    if (same) return;
    S.logged_cal = true, S.logged_rot = S.rot, S.logged_rect = S.rect;
    logf("vk: map editor: calibration: rotation order %s, angles negated %d, rectangle extents %s, rectangle normal %s", eg::rot_order_name(S.rot.order), S.rot.negate,
         S.rect.whole_extent ? "whole" : "half", S.rect.flip_normal ? "flipped (-u x v)" : "u x v");
    S.stale = true;
}

void remerge() {
    ell::MergeInput in;
    in.game = &S.game, in.edits = S.edits, in.rot = S.rot, in.rect = S.rect;
    in.objects = [](uint64_t h) { return S.objects.find(h); };
    in.emissive_exists = [](const me::Emissive& e) { return ell::emissive_target_exists(S.snap, S.objects, e); };
    S.merged = ell::merge(in, &S.report);
    S.markers.clear();   // (their indices were into the list just replaced; the next frame makes them again)
    S.stale = false;
}

void ensure_merged() {
    if (S.stale && S.edits) remerge();
}

const ell::ResolvedLight* selected() {
    if (!S.has_sel) return nullptr;
    ensure_merged();
    for (const ell::ResolvedLight& l : S.merged)
        if (l.source == S.sel_source && l.id == S.sel_id) return &l;
    return nullptr;
}

void select_light(const ell::ResolvedLight& l) {
    S.has_sel = true, S.sel_source = l.source, S.sel_id = l.id;
    S.light_selected = S.scroll_pending = true;
}

/// One log line for a drag, when it ends (a line for each frame of it filled the log: 243 lines for three drags)
void flush_edit_log() {
    if (!S.edit_pending) return;
    S.edit_pending = false;
    logf("vk: map editor: light edit: %s: %s (drag ended)", S.edit_id.c_str(), S.edit_what.c_str());
}
void edited(const std::string& what, const std::string& id) {
    S.stale = true;
    if (S.changed) S.changed();
    if (ImGui::GetCurrentContext() && ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::IsAnyItemActive()) {   // (a drag: the last value is the one said, at its end)
        if (S.edit_pending && S.edit_id != id) flush_edit_log();
        S.edit_pending = true, S.edit_what = what, S.edit_id = id;
        return;
    }
    flush_edit_log();
    logf("vk: map editor: light edit: %s: %s", id.c_str(), what.c_str());
}

/// One field of the selected light changed (by a widget or a script); the list is made again at once so the next widget reads the new value
bool edit_selected(ell::Field field, const ell::EditValue& v, bool quiet = false) {
    const ell::ResolvedLight* l = selected();
    if (!l || !S.edits) return false;
    const std::string id = l->id;
    const ell::EditResult r = ell::edit_field(S.edits, *l, S.game, field, v);
    if (r != ell::EditResult::kOk) return false;
    if (quiet) {   // (a drag's steps: told once at its end)
        S.stale = true;
        if (S.changed) S.changed();
        remerge();
        return true;
    }
    std::string what = ell::field_info(field).name;
    if (ell::field_info(field).count) {
        what += " =";
        for (int i = 0; i < ell::field_info(field).count; i++) what += " " + me::detail::float_text(v.f[i]);
    } else if (field == ell::Field::kEnabled) {
        what += v.on ? " on" : " off";
    } else {
        what += " = " + v.text;
    }
    edited(what, id);
    remerge();
    return true;
}

// ============================ drawing helpers ============================

bool project_point(const View& v, eg::V p, ImVec2* out) {
    const me::ProjectResult r = me::project(v.view_proj, p, v.conv, v.rect);
    if (r.status != me::ProjectStatus::kOk && r.status != me::ProjectStatus::kOutside) return false;
    if (!(std::fabs(r.x) < 20000.0f && std::fabs(r.y) < 20000.0f)) return false;
    return *out = ImVec2(r.x, r.y), true;
}

void draw_world_line(ImDrawList* dl, const View& v, eg::V a, eg::V b, ImU32 colour, float thickness) {
    ImVec2 pa, pb;
    if (project_point(v, a, &pa) && project_point(v, b, &pb) && !covered(pa.x, pa.y) && !covered(pb.x, pb.y)) dl->AddLine(pa, pb, colour, thickness);
}

void draw_world_polyline(ImDrawList* dl, const View& v, const eg::Polyline& p, ImU32 colour, float thickness) {
    const size_t n = p.points.size();
    for (size_t i = 0; i + 1 < n; i++) draw_world_line(dl, v, p.points[i], p.points[i + 1], colour, thickness);
    if (p.closed && n > 2) draw_world_line(dl, v, p.points[n - 1], p.points[0], colour, thickness);
}

void label_at(ImDrawList* dl, ImVec2 t, const char* text, ImU32 colour) {
    dl->AddText(ImVec2(t.x + 1, t.y + 1), IM_COL32(0, 0, 0, 230), text);
    dl->AddText(t, colour, text);
}

eg::V v3(const float* p) { return eg::from(p); }

/// The nearest placed objects that have a model bound, as boxes
struct BoxRef {
    uint32_t object = 0;
    eg::Obb box;
};

/// The model's space to the world for a placed object: x' = position + R (scale x), as 3x4 row by row
void model_xf(const ell::ObjectInfo& o, float xf[12]) {
    const eg::Mat3 r = eg::rotation_from(o.pose.rotation, S.rot);
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) xf[row * 4 + col] = r.m[row * 3 + col] * o.pose.scale[col];
        xf[row * 4 + 3] = o.pose.position[row];
    }
}

void surface_release(MkwVkSurface* s) {
    if (host && host->version >= 42 && host->editor_surface_release && (s->tris || s->segs)) host->editor_surface_release(s);
    *s = MkwVkSurface{};
}

/// The surface of a shape of an object (a piece of it, or the whole shape): the host loads the mesh on demand. false when there is none (the reason in s->reason)
bool fetch_surface(const ell::ObjectInfo& o, size_t shape_slot, int piece_request, eg::V point, MkwVkSurface* out) {
    *out = MkwVkSurface{};
    if (!host || host->version < 42 || !host->editor_surface || shape_slot >= o.shape_index.size() || o.model_project.empty()) return false;
    float xf[12];
    model_xf(o, xf);
    const float p[3] = {point.x, point.y, point.z};
    static const bool log_all = env_on("RX_VK_EDITOR_SURFACE_LOG");
    const auto began = std::chrono::steady_clock::now();
    if (log_all) logf("vk: map editor: surface: begin %s %s shape %d piece_request %d", o.model_name.c_str(), o.actor.c_str(), o.shape_index[shape_slot], piece_request);
    const bool got = host->editor_surface(o.model_project.c_str(), o.model_name.c_str(), o.shape_index[shape_slot], xf, p, 0.15f, piece_request, out) != 0;
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    if (ms > 100 || log_all) logf("vk: map editor: surface: %s %s shape %d took %lld ms (%u triangles)", o.model_name.c_str(), o.actor.c_str(), o.shape_index[shape_slot], ms, got ? out->tri_count : 0u);
    return got;
}

/// A surface's triangles as a translucent fill and its boundary as an outline, through the draw list, every triangle clipped at the camera's plane
void draw_surface(ImDrawList* dl, const View& v, const MkwVkSurface& sf, ImU32 tint, ImU32 outline) {
    for (uint32_t i = 0; i < sf.tri_count; i++) {
        editor_surface::P2 pts[4];
        const int n = editor_surface::clip_triangle(v.view_proj, sf.tris + 9 * i, v.rect, v.conv.flip_y, pts);
        if (n >= 3) {
            ImVec2 poly[4];
            for (int k = 0; k < n; k++) poly[k] = ImVec2(pts[k].x, pts[k].y);
            dl->AddConvexPolyFilled(poly, n, tint);
        }
    }
    for (uint32_t i = 0; i < sf.seg_count; i++) {
        editor_surface::P2 a, b;
        if (editor_surface::clip_segment(v.view_proj, sf.segs + 6 * i, sf.segs + 6 * i + 3, v.rect, v.conv.flip_y, &a, &b)) dl->AddLine(ImVec2(a.x, a.y), ImVec2(b.x, b.y), outline, 2.0f);
    }
}

/// The filters (vk_editor_filter.h) applied to one shape (a slot among the object's) and to an object
bool shape_visible(const ell::ObjectInfo& o, size_t slot) {
    const int cls = slot < o.shape_class.size() ? o.shape_class[slot] : 7;
    const bool glow = slot < o.shape_emissive.size() && o.shape_emissive[slot];
    return ef::shape_shown(S.filters, o.object_class, cls, glow);
}
bool object_visible(const ell::ObjectInfo& o) {
    bool any = false;
    for (size_t k = 0; k < o.shapes.size() && !any; k++) any = shape_visible(o, k);
    return ef::object_shown(S.filters, o.object_class, !o.shapes.empty(), any);
}

/// The boxes of one object's shapes under its placement (the model's whole bound when the summary has no shape box): what "the object's boxes"
/// are. The bound is the union of ALL the shapes, big frames and degenerate ones included: far larger than what one sees
std::vector<eg::Obb> world_boxes_of(const ell::ObjectInfo& o, std::vector<int>* shape_of = nullptr) {
    std::vector<eg::Obb> out;
    for (size_t k = 0; k < o.shapes.size(); k++) {
        if (!shape_visible(o, k)) continue;   // (a filtered surface is not there: the pick passes through)
        const eg::Obb b = eg::model_box_to_world(o.pose, S.rot, o.shapes[k]);
        if (b.half.x > 1e-4f && b.half.y > 1e-4f && b.half.z > 1e-4f) out.push_back(b), shape_of ? shape_of->push_back((int)k) : (void)0;
    }
    if (out.empty() && o.has_bound && o.shapes.empty() && object_visible(o)) out.push_back(eg::object_obb(o.pose, S.rot, o.bound_min, o.bound_max)), shape_of ? shape_of->push_back(-1) : (void)0;
    return out;
}

/// The centre of an object's largest box: where "the object" is looked for in the picture
eg::V main_centre(const ell::ObjectInfo& o) {
    eg::V c = v3(o.pose.position);
    float best = -1;
    for (const eg::Obb& b : world_boxes_of(o)) {
        const float vol = eg::obb_volume(b);
        if (vol > best) best = vol, c = b.center;
    }
    return c;
}

struct PointOwner {
    bool found = false;
    bool inside = false;
    uint32_t object = 0;
    size_t shape = 0;       // the box's number among the object's boxes
    int model_shape = -1;   // the model's shape it is (-1: the whole bound stood in)
    float distance = 0;
};

/// The object a world point belongs to: of all the objects' shape boxes, the smallest that holds it (with `slack`), else the nearest within `tolerance`
PointOwner owner_of_point(eg::V p, float slack, float tolerance) {
    std::vector<eg::Obb> boxes;
    std::vector<std::pair<uint32_t, size_t>> who;
    std::vector<int> shapes;
    for (uint32_t i = 0; i < S.objects.info.size(); i++) {
        std::vector<int> shape_of;
        const std::vector<eg::Obb> mine = world_boxes_of(S.objects.info[i], &shape_of);
        for (size_t k = 0; k < mine.size(); k++) boxes.push_back(mine[k]), who.push_back({i, k}), shapes.push_back(shape_of[k]);
    }
    const eg::PointPick r = eg::pick_by_point(boxes, p, slack, tolerance);
    PointOwner out;
    if (!r.found) return out;
    out.found = true, out.inside = r.inside, out.object = who[r.index].first, out.shape = who[r.index].second, out.model_shape = shapes[r.index], out.distance = r.distance;
    return out;
}

/// The surface under a world point: of the shapes whose boxes hold it (slack 10 cm), smallest box first, the first whose mesh has a triangle within 15 cm of it (a window pane in front of the
/// wall that surrounds it is found by its mesh, not by the wall's bigger box). false: none (a box owner stands in)
bool mesh_owner_of_point(eg::V p, PointOwner* own, MkwVkSurface* out, std::string* why = nullptr, eg::V* hit_point = nullptr) {
    *out = MkwVkSurface{};   // (every way out leaves it released-safe: the callers give it back whether or not a surface was found)
    if (why) why->clear();
    const auto fail = [&](const std::string& m) {
        if (why) *why = m;
        return false;
    };
    if (!host || host->version < 45 || !host->editor_ray || !host->editor_surface) return fail("this host cannot read meshes (version below 45)");
    // THE RAY AGAINST THE TRIANGLES is the test (the eye through the depth point); the depth point chooses among the hits and rejects those far from it. The game may draw a coarser level of detail
    // than the one the reader loads (up to 0.5 m apart, mostly under 0.03 m): the tolerance grows with the distance. No shape is skipped for its size: the work is bounded by a time budget and
    // the reader's cache (a shape is read once), and what does not fit this frame says so and is tried again at the next
    const bool have_eye = S.view.have_eye;
    const eg::V eye = have_eye ? eg::V{S.view.eye.x, S.view.eye.y, S.view.eye.z} : p;
    const float dist = eg::length(eg::sub(p, eye));
    const float tol = std::min(2.0f, 0.15f + 0.04f * dist);
    struct Cand { float volume; uint32_t object; size_t slot; };
    std::vector<Cand> cands;
    for (uint32_t i = 0; i < S.objects.info.size(); i++) {
        const ell::ObjectInfo& o = S.objects.info[i];
        for (size_t k = 0; k < o.shapes.size(); k++) {
            eg::Obb b = eg::model_box_to_world(o.pose, S.rot, o.shapes[k]);
            if (!ist::usable_half(b.half.x, b.half.y, b.half.z) || !shape_visible(o, k)) continue;   // (a flat box, a water plane's, is usable: it is inflated just below)
            b.half = {b.half.x + tol + 0.1f, b.half.y + tol + 0.1f, b.half.z + tol + 0.1f};
            if (eg::point_in_obb(p, b)) cands.push_back({eg::obb_volume(b), i, k});
        }
    }
    if (cands.empty()) return fail("no shape's box holds the point (within " + std::to_string(tol).substr(0, 4) + " m)");
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.volume < b.volume; });
    const auto began = std::chrono::steady_clock::now();
    const float org[3] = {eye.x, eye.y, eye.z};
    const eg::V to = eg::sub(p, eye);
    const bool can_ray = have_eye && dist > 1e-3f;
    const float dir[3] = {can_ray ? to.x / dist : 0.0f, can_ray ? to.y / dist : 0.0f, can_ray ? to.z / dist : 0.0f};
    float best_err = 1e30f, best_pt[3] = {0, 0, 0};
    int best_piece = -1;
    const Cand* best = nullptr;
    std::string unreadable, detail;   // (detail: what each shape said, for the log when nothing fits)
    size_t looked = 0;
    bool over_budget = false;
    for (const Cand& c : cands) {
        if (std::chrono::steady_clock::now() - began > std::chrono::milliseconds(150)) {
            over_budget = true;
            break;
        }
        looked++;
        const ell::ObjectInfo& o = S.objects.info[c.object];
        float xf[12];
        model_xf(o, xf);
        float t = 0, pt[3] = {0, 0, 0};
        int piece = -1;
        char why_buf[96] = "";
        if (can_ray) {
            const int r = host->editor_ray(o.model_project.c_str(), o.model_name.c_str(), o.shape_index[c.slot], xf, org, dir, &t, &piece, pt, why_buf);
            if (r < 0) {
                unreadable = why_buf;
                continue;
            }
            if (detail.size() < 1200) detail += std::string(1, (char)10) + "    " + o.actor + " / " + (c.slot < o.shape_materials.size() ? o.shape_materials[c.slot] : std::string("?")) + ": " + (r == 1 ? "the ray hits at " + std::to_string(t).substr(0, 6) + " m (depth " + std::to_string(dist).substr(0, 6) + ", off by " + std::to_string(t - dist).substr(0, 6) + ")" : std::string("the ray misses it"));
            if (r == 1 && std::fabs(t - dist) <= tol && std::fabs(t - dist) < best_err) best_err = std::fabs(t - dist), best = &c, best_piece = piece, std::copy(pt, pt + 3, best_pt);
        } else {   // (no eye: the triangle nearest the point)
            MkwVkSurface sf{};
            if (fetch_surface(o, c.slot, -2, p, &sf) && sf.tri_count) {
                best = &c, best_piece = sf.piece, best_err = 0, std::copy(&p.x, &p.x + 3, best_pt);
                surface_release(&sf);
                break;
            }
            surface_release(&sf);
        }
    }
    if (!best) {
        if (over_budget) return fail("over the time budget this frame (looked at " + std::to_string(looked) + " of " + std::to_string(cands.size()) + " shapes; tried again next frame)");
        if (!unreadable.empty() && looked == 1) return fail(unreadable);
        logf("vk: map editor: pick: no triangle within %.2f m of the depth point (%.2f m from the eye) along the view ray; %zu shapes:%s", (double)tol, (double)dist, looked, detail.c_str());
        return fail("no mesh triangle at the depth point (" + std::to_string(looked) + " shapes tried" + (unreadable.empty() ? "" : "; one: " + unreadable) + ")");
    }
    MkwVkSurface sf{};
    if (!fetch_surface(S.objects.info[best->object], best->slot, best_piece >= 0 ? best_piece : -2, eg::V{best_pt[0], best_pt[1], best_pt[2]}, &sf) || !sf.tri_count) {
        const std::string reason = sf.reason[0] ? sf.reason : "its piece could not be built";
        surface_release(&sf);
        return fail(reason);
    }
    *out = sf;
    *own = PointOwner{};
    own->found = own->inside = true, own->object = best->object, own->model_shape = (int)best->slot;
    if (hit_point) *hit_point = eg::V{best_pt[0], best_pt[1], best_pt[2]};
    return true;
}

/// The boxes of the placed objects with a model bound near the eye, the nearest first. `display`: for drawing, the ones whose longest side is over
/// the limit and the ones the camera is inside are left out (a click's hits leave out only the second: eg::pick_boxes does)
std::vector<BoxRef> object_boxes(const View& v, float max_distance, size_t cap, bool display = false) {
    std::vector<BoxRef> out;
    if (!S.snap || !v.have_eye) return out;
    struct Nearby {
        uint32_t i;
        float d;
    };
    std::vector<Nearby> nearby;
    for (uint32_t i = 0; i < S.objects.info.size(); i++) {
        const ell::ObjectInfo& o = S.objects.info[i];
        if (!o.has_bound) continue;
        const float d = editor_logic::distance_between(v.eye, o.pose.position);
        if (d <= max_distance) nearby.push_back({i, d});
    }
    std::sort(nearby.begin(), nearby.end(), [](const Nearby& a, const Nearby& b) { return a.d < b.d || (a.d == b.d && a.i < b.i); });
    if (!display && nearby.size() > cap) nearby.resize(cap);
    for (const Nearby& n : nearby) {
        const ell::ObjectInfo& o = S.objects.info[n.i];
        for (const eg::Obb& box : world_boxes_of(o)) {
            if (display && (eg::longest_side(box) > S.box_max_side || eg::point_in_obb(v.eye, box))) continue;
            out.push_back({n.i, box});
        }
        if (out.size() >= cap) break;
    }
    return out;
}

void draw_box(ImDrawList* dl, const View& v, const eg::Obb& b, ImU32 colour, float thickness) {
    const auto c = eg::obb_corners(b);
    for (const auto& e : eg::obb_edges()) draw_world_line(dl, v, c[(size_t)e[0]], c[(size_t)e[1]], colour, thickness);
}

/// The box as a translucent tint with its outline: the highlight of a surface under the cursor or a material row's hover (a shape box until the mesh reader gives the triangles)
void draw_surface_mark(ImDrawList* dl, const View& v, eg::V at, ImU32 outline) {   // (a ring and a cross on the surface at a point, for a shape too large to tint: a ground, a wall of the whole street)
    const me::ProjectResult r = me::project(v.view_proj, {at.x, at.y, at.z}, v.conv, v.rect);
    if (r.status != me::ProjectStatus::kOk) return;
    dl->AddCircle(ImVec2(r.x, r.y), 22.0f, outline, 28, 3.0f);
    dl->AddCircle(ImVec2(r.x, r.y), 4.0f, outline, 12, 2.0f);
}

constexpr float kTintMaxSide = 12.0f;   // metres: a shape box longer than this is not tinted (its box says nothing about the surface); a ring marks the point instead

void draw_box_tint(ImDrawList* dl, const View& v, const eg::Obb& b, ImU32 tint, ImU32 outline) {
    const auto c = eg::obb_corners(b);
    static const int faces[6][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}};
    for (const auto& f : faces) {
        ImVec2 pts[4];
        bool ok = true;
        for (int k = 0; k < 4; k++) {
            const me::ProjectResult r = me::project(v.view_proj, {c[(size_t)f[k]].x, c[(size_t)f[k]].y, c[(size_t)f[k]].z}, v.conv, v.rect);
            if (r.status != me::ProjectStatus::kOk) ok = false;
            pts[k] = ImVec2(r.x, r.y);
        }
        if (ok) dl->AddConvexPolyFilled(pts, 4, tint);
    }
    draw_box(dl, v, b, outline, 2.0f);
}

/// The reach of a light, THE one number the card says ("reaches about N m") and the picture draws: for a point or spot of yours the game's derived range when it can be read, else the formula
/// from the intensity and the exposure (els::drawn_reach); any other light its stored range
float light_reach(const ell::ResolvedLight& l, bool read_live) {
    const bool mine = l.user && (l.kind == ell::Kind::kPoint || l.kind == ell::Kind::kSpot);
    float live = 0;
    if (mine && read_live && S.snap && host && host->version >= 39 && host->live_read) {
        bool spare = false;
        const std::string object = S.live.object_of(l.id, &spare);
        MkwVkLiveLight r;
        if (!object.empty() && host->live_read(S.snap->scene, object.c_str(), &r) && r.found) live = r.range;
    }
    return els::drawn_reach(mine, l.local.intensity, S.exposure, live, l.local.range);
}

/// A polyline drawn dashed (every second segment): the source radius's sphere, apart from the reach's
void draw_world_polyline_dashed(ImDrawList* dl, const View& v, const eg::Polyline& p, ImU32 colour, float thickness) {
    const size_t n = p.points.size();
    for (size_t i = 0; i + 1 < n; i += 2) draw_world_line(dl, v, p.points[i], p.points[i + 1], colour, thickness);
}

/// A light's own outline in the world: a rectangle's edges and normal, a spot's cone, and, for the selected one, its range
void draw_light_shape(ImDrawList* dl, const View& v, const ell::ResolvedLight& l, ImU32 colour, bool full) {
    const eg::V p = v3(l.position), dir = v3(l.direction);
    const float shown_reach = light_reach(l, full);
    const float reach = shown_reach > 0 ? shown_reach : 2.0f;   // (a spot's cone is drawn to the reach the card says)
    if (l.kind == ell::Kind::kSpot) {
        const float length = full ? reach : std::min(reach, 2.5f);
        // (degrees; the outline is the larger of the two angles: in a fifth of the baked spots the inner one is the larger, so which is which is not relied on)
        const float wide = std::max(l.local.inner, l.local.outer) > 0 ? std::max(l.local.inner, l.local.outer) : 30.0f;
        const float narrow = std::min(l.local.inner, l.local.outer);
        for (const eg::Polyline& pl : eg::cone_lines(p, dir, wide, length, full ? 32 : 16)) draw_world_polyline(dl, v, pl, colour, full ? 1.8f : 1.2f);
        if (full && narrow > 0 && narrow < wide) draw_world_polyline(dl, v, eg::cone_lines(p, dir, narrow, length, 24)[4], faded(colour, 140), 1.0f);
    } else if (l.kind == ell::Kind::kRect) {
        const eg::V a = eg::mul(v3(l.axis_u), l.half_extent[0]), b = eg::mul(v3(l.axis_v), l.half_extent[1]);
        const eg::V corner[4] = {eg::add(eg::add(p, a), b), eg::sub(eg::add(p, b), a), eg::sub(eg::sub(p, a), b), eg::sub(eg::add(p, a), b)};
        for (int k = 0; k < 4; k++) draw_world_line(dl, v, corner[k], corner[(k + 1) % 4], colour, full ? 2.2f : 1.6f);
        const float arrow = std::max(0.3f, std::min(1.0f, std::min(l.half_extent[0], l.half_extent[1])));
        draw_world_line(dl, v, p, eg::add(p, eg::mul(dir, arrow)), colour, 1.6f);   // (both faces: which way it emits is not known)
        draw_world_line(dl, v, p, eg::sub(p, eg::mul(dir, arrow)), faded(colour, 150), 1.2f);
    }
    if (full) {
        const float range = l.kind == ell::Kind::kRect ? 0.0f : shown_reach;
        if (range > 0)
            for (const eg::Polyline& pl : eg::sphere_circles(p, range)) draw_world_polyline(dl, v, pl, faded(colour, 60), 1.0f);
        if (l.user && l.kind != ell::Kind::kRect && l.local.radius > 0.005f)   // (the source radius: a second, small sphere, dashed)
            for (const eg::Polyline& pl : eg::sphere_circles(p, l.local.radius, 24)) draw_world_polyline_dashed(dl, v, pl, IM_COL32(255, 255, 255, 200), 1.2f);
    }
}

void draw_light_markers(ImDrawList* dl, const View& v) {
    ensure_merged();
    for (uint32_t& d : S.drawn) d = 0;
    const float r = std::max(3.0f, v.picture_h * 0.0045f);
    int labels = 0;
    char text[160];
    const ell::ResolvedLight* sel = selected();
    for (const ell::LightMarker& m : S.markers) {
        if (m.index >= S.merged.size() || covered(m.x, m.y)) continue;
        const ell::ResolvedLight& l = S.merged[m.index];
        const bool is_sel = sel && &l == sel;
        const int alpha = l.enabled ? 255 : 90;
        const ImU32 colour = faded(kColours[(int)l.source], alpha);
        S.drawn[(int)l.source]++;
        const ImVec2 at(m.x, m.y);
        if (l.kind == ell::Kind::kSpot || l.kind == ell::Kind::kRect) draw_light_shape(dl, v, l, colour, false);
        dl->AddCircleFilled(at, r + 1.5f, IM_COL32(0, 0, 0, l.enabled ? 200 : 90));
        if (l.kind == ell::Kind::kAmplifier) {
            dl->AddQuadFilled(ImVec2(at.x, at.y - r - 1), ImVec2(at.x + r + 1, at.y), ImVec2(at.x, at.y + r + 1), ImVec2(at.x - r - 1, at.y), colour);
        } else {
            dl->AddCircleFilled(at, r, colour);
        }
        if (l.changed) dl->AddCircle(at, r + 3.5f, faded(kEdited, alpha), 16, 1.6f);
        if (is_sel) {
            draw_light_shape(dl, v, l, IM_COL32(255, 255, 255, 255), true);
            dl->AddCircle(at, r + 6.0f, IM_COL32(255, 255, 255, 255), 24, 2.0f);
        }
        const bool near_cursor = v.cursor && (m.x - v.cursor_x) * (m.x - v.cursor_x) + (m.y - v.cursor_y) * (m.y - v.cursor_y) <= 36.0f * 36.0f;
        if (is_sel || (labels < kMaxLabels && (near_cursor || m.distance <= 5.0f))) {
            std::snprintf(text, sizeof text, "%s%s", l.name.c_str(), l.enabled ? "" : " (off)");
            const ImVec2 where(at.x + r + 6.0f, at.y - ImGui::GetFontSize() * 0.5f);
            if (claim_label(where.x, where.y, text, is_sel)) {   // (nearest first; one that would overlap another is left out, its dot stays)
                if (!is_sel) labels++;
                label_at(dl, where, text, is_sel ? IM_COL32(255, 255, 140, 255) : IM_COL32(255, 255, 255, 230));
            }
        }
    }
}

// ============================ the windows ============================

const char* const kKindNames[] = {"point", "spot", "rectangle"};

void colour_swatch(const float* c, float scale = 1.0f) {
    const ImVec4 col(std::min(1.0f, c[0] * scale), std::min(1.0f, c[1] * scale), std::min(1.0f, c[2] * scale), 1.0f);
    ImGui::PushID(c);   // (the colour's own address: one swatch to a colour, so no two share an identity)
    ImGui::ColorButton("##sw", col, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(ImGui::GetFontSize(), ImGui::GetFontSize()));
    ImGui::PopID();
}

/// The largest component, to bring a colour times a huge intensity into a swatch's range
float swatch_scale(const float* c) {
    const float m = std::max(c[0], std::max(c[1], c[2]));
    return m > 1.0f ? 1.0f / m : 1.0f;
}

void palette_rows(const MkwVkMapPalette& p) {
    if (p.has & 0x1u) ImGui::Text("ambient intensity %.3g", (double)p.ambient_intensity);
    if (p.has & 0x2u) colour_swatch(p.hemi_top), ImGui::SameLine(), ImGui::Text("hemisphere top %.3g %.3g %.3g", (double)p.hemi_top[0], (double)p.hemi_top[1], (double)p.hemi_top[2]);
    if (p.has & 0x4u) colour_swatch(p.hemi_bottom), ImGui::SameLine(), ImGui::Text("hemisphere bottom %.3g %.3g %.3g", (double)p.hemi_bottom[0], (double)p.hemi_bottom[1], (double)p.hemi_bottom[2]);
    if (p.has & 0x8u) ImGui::Text("hemisphere intensity %.3g", (double)p.hemi_intensity);
    if (p.has & 0x10u) colour_swatch(p.sun_color, swatch_scale(p.sun_color)), ImGui::SameLine(), ImGui::Text("sun %.3g %.3g %.3g", (double)p.sun_color[0], (double)p.sun_color[1], (double)p.sun_color[2]);
    if (p.has & 0x20u) ImGui::Text("sun intensity %.3g", (double)p.sun_intensity);
    if (p.has & 0x40u) colour_swatch(p.fog_color), ImGui::SameLine(), ImGui::Text("fog %.3g %.3g %.3g", (double)p.fog_color[0], (double)p.fog_color[1], (double)p.fog_color[2]);
    if (p.has & 0x80u) ImGui::Text("fog start %.4g", (double)p.fog_start);
    if (p.has & 0x100u) ImGui::Text("fog end %.4g", (double)p.fog_end);
    if (p.has & 0x200u) ImGui::Text("exposure %.3g", (double)p.exposure);
}

void palette_rows_hemisphere(const MkwVkMapPalette& p) {
    if (p.has & 0x2u) colour_swatch(p.hemi_top), ImGui::SameLine(), ImGui::Text("top %.3g %.3g %.3g", (double)p.hemi_top[0], (double)p.hemi_top[1], (double)p.hemi_top[2]);
    if (p.has & 0x4u) colour_swatch(p.hemi_bottom), ImGui::SameLine(), ImGui::Text("bottom %.3g %.3g %.3g", (double)p.hemi_bottom[0], (double)p.hemi_bottom[1], (double)p.hemi_bottom[2]);
    if (p.has & 0x8u) ImGui::Text("intensity %.3g", (double)p.hemi_intensity);
}

const char* slot_name(uint8_t s) {
    switch (s) {
    case HOS_SLOT_DEFAULT: return "default palette";
    case HOS_SLOT_INDOOR: return "indoor fixed palette";
    case HOS_SLOT_AREA: return "area palette";
    case HOS_SLOT_BLUESKY: return "blue sky time table";
    case HOS_SLOT_CLOUDY: return "cloudy time table";
    default: return "slot";
    }
}

void draw_environment(const MkwVkMapLighting& l) {
    ImGui::TextWrapped("Environment set: %s; world: %s", l.env_set ? l.env_set : "", l.world ? l.world : "");
    if (l.has_main_light) ImGui::Text("Main light: azimuth %.1f, elevation %.1f", (double)l.main_light_azimuth, (double)l.main_light_elevation);
    for (uint32_t i = 0; i < l.env_light_count; i++) {
        const MkwVkMapEnvLight& e = l.env_lights[i];
        ImGui::PushID((int)i);
        ImGui::Text("%s light%s: intensity %.3g", e.kind == 1 ? "Directional" : "Hemisphere", e.enable ? "" : " (off)", (double)e.intensity);
        colour_swatch(e.color_a, swatch_scale(e.color_a)), ImGui::SameLine(), ImGui::Text("%s %.3g %.3g %.3g", e.kind == 1 ? "diffuse" : "sky", (double)e.color_a[0],
                                                                                         (double)e.color_a[1], (double)e.color_a[2]);
        if (e.has_direction) ImGui::Text("direction %.3f %.3f %.3f", (double)e.direction[0], (double)e.direction[1], (double)e.direction[2]);
        ImGui::PopID();
    }
    for (uint32_t i = 0; i < l.slot_count; i++) {
        const MkwVkMapEnvSlot& s = l.slots[i];
        ImGui::PushID((int)(1000 + i));
        char head[200];
        std::snprintf(head, sizeof head, "%s%s%s: %s", slot_name(s.slot), s.condition[0] ? " when " : "", s.condition, s.file);
        if (ImGui::TreeNode(head)) {
            if (s.has_palette) palette_rows(s.palette);
            if (s.is_table && !s.entry_count) ImGui::TextDisabled("no entries");
            for (uint32_t k = 0; k < s.entry_count; k++) {
                const MkwVkMapTimeEntry& e = s.entries[k];
                ImGui::PushID((int)k);
                char row[160];
                std::snprintf(row, sizeof row, "%02d:%02d %s%s", e.hour, e.minute, e.name, e.has_palette ? "" : " (palette not there)");
                if (ImGui::TreeNode(row)) {
                    if (e.has_palette) palette_rows(e.palette);
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (l.light_time_count) {
        ImGui::Text("Light time tables: %u entries; %u placed objects name one", l.light_time_count, l.object_time_keys);
    }
}

void draw_fog(const MkwVkMapLighting& l) {
    for (uint32_t i = 0; i < l.fog_count; i++) {
        const MkwVkMapFog& f = l.fog[i];
        ImGui::PushID((int)i);
        char head[200];
        std::snprintf(head, sizeof head, "%016llx %s at %.1f %.1f %.1f", (unsigned long long)f.hash, f.fog_params, (double)f.translate[0], (double)f.translate[1], (double)f.translate[2]);
        if (ImGui::TreeNode(head)) {
            ImGui::Text("size %.1f %.1f %.1f (%s list)", (double)f.scale[0], (double)f.scale[1], (double)f.scale[2], f.list ? "dynamic" : "static");
            for (uint32_t k = 0; k < f.value_count; k++) ImGui::Text("%s = %s", f.values[k].key, f.values[k].value);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
}

void draw_light_rows(ell::Source source, float u) {
    const size_t n = ell::count_by_source(S.merged)[(size_t)source];
    if (!n) return;   // (a list with no row has no header)
    char head[96];
    std::snprintf(head, sizeof head, "%s (%zu)###src%d", ell::source_title(source), n, (int)source);
    const bool here = S.scroll_pending && S.has_sel && S.sel_source == source;   // (the selected light is in this list: open it, scroll to its row)
    if (here) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    else if (source == ell::Source::kUser) ImGui::SetNextItemOpen(true, ImGuiCond_Once);   // (yours are open at first)
    if (!ImGui::CollapsingHeader(head)) return;
    const me::Vec3* eye = S.view.have_eye ? &S.view.eye : nullptr;
    const std::vector<ell::ListedLight> rows = ell::list_lights(S.merged, source, S.filter, eye, ell::kMaxLightRows);
    const float line = ImGui::GetTextLineHeightWithSpacing();
    if (rows.empty()) return;
    ImGui::PushID((int)source);
    if (ImGui::BeginTable("rows", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit, ImVec2(0.0f, std::min((float)rows.size() + 1.0f, 9.0f) * line + 4.0f * u))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Metres");
        ImGui::TableSetupColumn("State");
        ImGui::TableHeadersRow();
        int sel_row = -1;
        for (size_t i = 0; here && i < rows.size(); i++)
            if (S.merged[rows[i].index].id == S.sel_id) sel_row = (int)i;
        ImGuiListClipper clip;
        clip.Begin((int)rows.size());
        if (sel_row >= 0) clip.IncludeItemByIndex(sel_row);
        while (clip.Step())
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
                const ell::ResolvedLight& l = S.merged[rows[(size_t)i].index];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(i);
                ImGui::PushStyleColor(ImGuiCol_Text, faded(kColours[(int)l.source], 255));
                if (ImGui::Selectable(l.name.c_str(), S.has_sel && S.sel_source == l.source && S.sel_id == l.id, ImGuiSelectableFlags_SpanAllColumns)) select_light(l), S.frame_req = FrameRequest{FrameRequest::kLight, 0, l.id, -1};
                if (i == sel_row) ImGui::SetScrollHereY(0.5f);
                if (ImGui::IsItemHovered()) S.row_hover_light = l.id;   // (its marker is ringed in the picture)
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered() && ImGui::CalcTextSize(l.name.c_str()).x > ImGui::GetContentRegionAvail().x) ImGui::SetTooltip("%s", l.name.c_str());   // (cut by the column: named in full)
                ImGui::PopID();
                ImGui::TableSetColumnIndex(1);
                if (rows[(size_t)i].distance >= 0) ImGui::Text("%.1f", (double)rows[(size_t)i].distance);
                ImGui::TableSetColumnIndex(2);
                ImGui::TextUnformatted(!l.placed ? "not placed" : !l.enabled ? (l.disabled_by_user ? "off (you)" : "off") : l.changed ? "changed" : l.stale ? "stale" : "");
            }
        ImGui::EndTable();
        if (sel_row >= 0) ImGui::SetScrollHereY(0.3f);   // (and the tab's own scroll brings the list into view)
    }
    ImGui::PopID();
}

const char* const kAmbientModes[] = {"The game's palette", "A fixed colour", "The sky's average"};

void draw_ambient() {
    if (!S.edits) return;
    me::Ambient a = S.edits->ambient;
    int mode = (int)a.mode;
    ImGui::SetNextItemWidth(-FLT_MIN);
    bool changed = ImGui::Combo("##ambient", &mode, kAmbientModes, 3);
    a.mode = (me::AmbientMode)mode;
    if (a.mode == me::AmbientMode::kFixed) {
        changed |= ImGui::ColorEdit3("top##amb", a.top, ImGuiColorEditFlags_Float);
        changed |= ImGui::ColorEdit3("bottom##amb", a.bottom, ImGuiColorEditFlags_Float);
    }
    if (a.mode != me::AmbientMode::kPalette) changed |= ImGui::DragFloat("intensity##amb", &a.intensity, 0.01f, 0.0f, 100.0f, "%.3f");
    if (changed && !(a == S.edits->ambient)) {
        S.edits->ambient = a;
        edited(std::string("ambient mode ") + me::ambient_mode_name(a.mode), "ambient");
    }
    ImGui::TextDisabled("Ambient: saved; not lit in the game yet.");
}

void draw_rt_light_group(const ell::ResolvedLight& cur);
void draw_light_fields(float u);

/// A warning-coloured line: only for a state or a fault, a few words
void warn_line(const std::string& text) {
    if (!text.empty()) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", text.c_str());
}

/// A full-width primary button: greyed with its few words when blocked, the explanation as a tooltip
bool primary_button(const elay::Button& b, float height) {
    ImGui::BeginDisabled(!b.enabled);
    const bool pressed = ImGui::Button(b.label.c_str(), ImVec2(ImGui::GetContentRegionAvail().x, height));
    ImGui::EndDisabled();
    if (!b.tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", b.tip.c_str());
    if (!b.enabled) warn_line(b.why);
    return pressed && b.enabled;
}

/// A small secondary button
bool small_button(const elay::Button& b) {
    ImGui::BeginDisabled(!b.enabled);
    const bool pressed = ImGui::SmallButton(b.label.c_str());
    ImGui::EndDisabled();
    if (!b.tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", b.tip.c_str());
    return pressed && b.enabled;
}

/// A small "Reload map" button: saves, then the game sends Link away and back so that the saved lights show under their own names
void reload_map_button() {
    if (!host || host->version < 39 || !host->live_reload_map) return;
    const bool changing = S.live.changing();   // (a map change is under way: the button is not offered, nothing is asked twice)
    ImGui::BeginDisabled(changing);
    const bool pressed = ImGui::SmallButton("Reload map") && !changing;
    ImGui::EndDisabled();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    S.reload_rect[0] = a.x, S.reload_rect[1] = a.y, S.reload_rect[2] = b.x, S.reload_rect[3] = b.y;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", changing ? "A map change is under way." : "Saves are read when a map loads: a light saved now shows under its own name after this. Link goes to the entrance of this map. Live writes still queued are dropped first: they are in the saved file.");
    if (pressed) {
        if (S.save_hook) S.save_hook();
        const int ticket = host->live_reload_map();
        logf("vk: map editor: live lights: reload this map: %s", ticket ? "asked (the game takes it at the player's next update)" : "this map is not a place the host can send Link to");
    }
}

/// The top of the Lights tab: whether the lights follow the editor in the game, the spares, and "reload this map"
void draw_live_summary() {
    if (!S.snap || !host || host->version < 39 || !host->live_info) return;   // (a host with no live lights: nothing to say)
    if (S.live.available()) {
        ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.6f, 1.0f), "Live");
        ImGui::SameLine();
        ImGui::TextDisabled("%d / %d", S.live.spares_free(editor_live::kSpot), S.live.spares_free(editor_live::kPoint));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Free light slots: spots / points. Each light of yours takes one until the next map load.");
    } else {
        warn_line("live editing off");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", S.live.reason().c_str());
    }
    ImGui::SameLine();
    reload_map_button();
    // the switch for the game's own lights: their markers in the picture (the same setting as Advanced > View), so one can be clicked there
    bool game_lights = S.kinds_on[0] || S.kinds_on[1];
    if (ImGui::Checkbox("Game lights", &game_lights)) S.kinds_on[0] = S.kinds_on[1] = game_lights;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Show the markers of the game's placed and object lights in the picture; click one to select it.");
}

void draw_mark_rows();

void draw_lights_tab_body(float u) {
    ensure_merged();
    const MkwVkMapLighting* l = S.snap && S.snap->lighting ? S.snap->lighting : nullptr;
    if (!S.snap) return;   // (no map yet: nothing to show)
    draw_live_summary();
    if (!l) warn_line("no lighting data");
    else if (l->reason[0]) {
        warn_line("lighting not read");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", l->reason);
    } else if (l->failures) {
        warn_line(std::to_string(l->failures) + " parts unread");
    }
    if (!S.report.missing.empty() || !S.report.stale.empty()) {
        warn_line(std::to_string(S.report.missing.size() + S.report.stale.size()) + " unmatched");
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted("The file names things the scene does not have, or lights that changed:");
            for (const std::string& s : S.report.missing) ImGui::TextUnformatted(s.c_str());
            for (const std::string& s : S.report.stale) ImGui::TextUnformatted(s.c_str());
            ImGui::EndTooltip();
        }
    }
    if (ImGui::CollapsingHeader("Markers")) {
        for (int i = 0; i < ell::kSources; i++) {
            if (i % 3) ImGui::SameLine();
            char name[64];
            std::snprintf(name, sizeof name, "%s##mk%d", ell::source_title((ell::Source)i), i);
            ImGui::PushStyleColor(ImGuiCol_Text, kColours[i]);
            ImGui::Checkbox(name, &S.kinds_on[i]);
            ImGui::PopStyleColor();
        }
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##lightfilter", "Find", S.filter, sizeof S.filter);
    draw_light_rows(ell::Source::kUser, u);   // (yours first and open; the game's lights folded below, their markers off unless switched on in View)
    for (int i = 0; i < ell::kSources; i++)
        if ((ell::Source)i != ell::Source::kUser) draw_light_rows((ell::Source)i, u);
    S.scroll_pending = false;
    draw_mark_rows();   // (the marks beside your lights: only when there are some)
    draw_light_fields(u);
}

/// The Scene tab: the ambient of the scene (yours), the environment and the fog volumes (read-only)
/// The game's own hemisphere values (top, bottom, intensity) of the first palette slot that has them, read-only
void draw_game_hemisphere(const MkwVkMapLighting* l) {
    if (!l) return;
    for (uint32_t i = 0; i < l->slot_count; i++) {
        const MkwVkMapEnvSlot& s = l->slots[i];
        if (!s.has_palette || !(s.palette.has & 0xEu)) continue;
        ImGui::TextDisabled("The game's hemisphere (%s, read-only):", slot_name(s.slot));
        palette_rows_hemisphere(s.palette);
        return;
    }
    ImGui::TextDisabled("The game's hemisphere: this scene's snapshot has none.");
}

void draw_scene_tab_body() {
    const MkwVkMapLighting* l = S.snap && S.snap->lighting ? S.snap->lighting : nullptr;
    if (!S.snap) return void(ImGui::TextDisabled("no map yet"));
    ImGui::TextColored(ImVec4(0.6f, 1.0f, 0.7f, 1.0f), "The scene's ambient (yours)");
    draw_ambient();
    draw_game_hemisphere(l);
    ImGui::Separator();
    if (!l) return void(ImGui::TextWrapped("This host gives no lighting (version below 37)."));
    ImGui::TextColored(ImVec4(0.6f, 1.0f, 0.7f, 1.0f), "Environment (read-only)");
    draw_environment(*l);
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.6f, 1.0f, 0.7f, 1.0f), "Fog volumes (read-only): %u", l->fog_count);
    draw_fog(*l);
}


bool draw_beam_widgets(me::Beam* b);

/// The kind of a user's light changed (a point, a spot or a rectangle): in the game it moves to a spare of the other kind
void set_user_kind(int user_index, me::LightKind kind) {
    if (!S.edits || user_index < 0 || (size_t)user_index >= S.edits->lights.size() || S.edits->lights[(size_t)user_index].kind == kind) return;
    const std::string id = S.edits->lights[(size_t)user_index].id;
    S.edits->lights[(size_t)user_index].kind = kind;
    edited(std::string("kind ") + me::light_kind_name(kind), id);
    remerge();
}

/// "Ray tracing": a light's values for the later ray tracing renderers, in a collapsed group. A change goes through the same edit as any field
/// (a shipped light gets an override holding the block)
void draw_rt_light_group(const ell::ResolvedLight& cur) {
    if (S.show_rt) ImGui::SetNextItemOpen(true);
    const bool open_rt = ImGui::CollapsingHeader("Ray tracing");
    if (S.show_rt) S.show_rt = false, ImGui::SetScrollHereY(0.15f);   // (the show-rt verb: the group is opened and scrolled to)
    if (!open_rt) return;
    ImGui::PushID("rt");
    me::RtLight r = cur.rt;
    ell::EditValue ev;
    const auto push = [&](ell::Field f, float a, float b = 0.0f) {
        ev = ell::EditValue{};
        ev.f[0] = a, ev.f[1] = b;
        edit_selected(f, ev);
    };
    if (cur.kind == ell::Kind::kPoint || cur.kind == ell::Kind::kSpot) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat("##size", &r.size, 0.01f, 0.0f, 1000.0f, "Scatter %.3f m")) push(ell::Field::kRtSize, r.size);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The source size for ray tracing: 0 is a sharp point, larger is softer and more area-like.");
    } else if (cur.kind == ell::Kind::kRect) {
        me::Beam b = r.beam;
        if (draw_beam_widgets(&b)) {
            if (b.spread != r.beam.spread) push(ell::Field::kRtSpread, b.spread);
            if (b.mode != r.beam.mode) ev = ell::EditValue{}, ev.text = me::emit_mode_name(b.mode), edit_selected(ell::Field::kRtMode, ev);
            if (b.tilt[0] != r.beam.tilt[0] || b.tilt[1] != r.beam.tilt[1]) push(ell::Field::kRtTilt, b.tilt[0], b.tilt[1]);
            if (b.side != r.beam.side) ev = ell::EditValue{}, ev.text = me::emit_side_name(b.side), edit_selected(ell::Field::kRtSide, ev);
            if (b.reach != r.beam.reach) push(ell::Field::kRtReach, b.reach);
        }
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::DragFloat("##rtstrength", &r.strength, 0.01f, 0.0f, 1e6f, "Strength x%.2f")) push(ell::Field::kRtStrength, r.strength);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A factor on the brightness, for ray tracing only.");
    bool shadows = r.shadows;
    if (ImGui::Checkbox("Casts shadows", &shadows)) ev = ell::EditValue{}, ev.on = shadows, edit_selected(ell::Field::kRtShadows, ev);
    ImGui::PopID();
}

/// The light's state in the game, in one word, and what stands in for it
/// One line when a light of yours cannot be seen, and why (vk_editor_light_scale.h), with "Frame it" when it is out of the picture


/// The range the game derived for the light (read-only)

/// The mark's strength and colour, at once (the entry edited in place: it applies as you go)
bool draw_emissive_main(me::Emissive& e) {
    bool changed = false;
    float strength = e.strength;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::DragFloat("##strength", &strength, 0.05f, 0.0f, 1e6f, "Strength %.2f")) e.strength = strength, changed = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How strong a light the surface casts into the scene. Ray tracing only.");
    bool has_colour = e.color.has_value();
    if (ImGui::Checkbox("Colour", &has_colour)) changed = true, e.color = has_colour ? std::optional<std::array<float, 3>>(std::array<float, 3>{1, 1, 1}) : std::nullopt;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Off: the surface's own colour.");
    if (e.color) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= ImGui::ColorEdit3("##ecol", e.color->data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoLabel);
    }
    return changed;
}

/// "More": the texture, blur, spread, direction, side, reach and condition of a mark, folded
bool draw_emissive_more(me::Emissive& e, const MkwVkMapMaterial* mat) {
    bool changed = false;
    if (!ImGui::CollapsingHeader("More")) return false;
    if (mat) {
        const char* shown = e.texture.empty() ? "Pattern: own" : e.texture.c_str();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##etex", shown)) {
            if (ImGui::Selectable("Pattern: own", e.texture.empty())) e.texture.clear(), changed = true;
            for (uint32_t k = 0; k < mat->emission_map_count; k++)
                if (ImGui::Selectable(mat->emission_maps[k].texture, e.texture == mat->emission_maps[k].texture)) e.texture = mat->emission_maps[k].texture, changed = true;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Which texture gives the light its pattern: the material's own emission map, or another of its maps.");
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= ImGui::SliderFloat("##blur", &e.blur, 0.0f, 1.0f, "Blur %.2f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("0: the pattern as it is. 1: one averaged colour.");
    changed |= draw_beam_widgets(&e.beam);
    char cond[96];
    std::snprintf(cond, sizeof cond, "%s", e.condition.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##econd", "Condition", cond, sizeof cond)) e.condition = cond, changed = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Free text, for later: the state this light is on in.");
    return changed;
}

void draw_light_fields(float u) {
    const ell::ResolvedLight* l = selected();
    if (!l) return;   // (nothing selected: nothing drawn)
    ell::ResolvedLight cur = *l;   // (a copy: an edit makes the list again)
    ell::Values v = cur.local;
    ell::EditValue ev;
    const bool user = cur.user && cur.user_index >= 0;
    const bool scaled = cur.user && cur.kind != ell::Kind::kRect;   // (the lights you make: the usable scale; the game's own keep their raw fields)
    // ---- the layout's inputs ----
    bool spare = false;
    const std::string object = cur.kind == ell::Kind::kRect || (!cur.user && !cur.changed) ? std::string() : S.live.object_of(cur.id, &spare);
    const editor_live::State st = S.live.state_of(cur.id);
    elay::LightInput in;
    in.user = cur.user, in.is_point = cur.kind == ell::Kind::kPoint, in.is_spot = cur.kind == ell::Kind::kSpot, in.is_rect = cur.kind == ell::Kind::kRect;
    in.live_available = S.live.available(), in.enabled = !cur.disabled_by_user && cur.enabled, in.changed = cur.changed;
    in.state = st == editor_live::State::kLive ? 0 : st == editor_live::State::kOff ? 1 : st == editor_live::State::kAfterReload ? 2 : st == editor_live::State::kAfterRestart ? 3 : st == editor_live::State::kNotShown ? 4 : 0;
    in.no_spare = st == editor_live::State::kAfterReload && S.live.spares_free(cur.kind == ell::Kind::kSpot ? 1 : 0) <= 0;
    const float reach = light_reach(cur, true);   // (the number the picture draws too)
    in.reach = reach, in.too_dim = scaled && reach < els::kTooDimReach;
    elay::LightLayout L = elay::light_layout(in);
    els::Why why;
    if (cur.user && cur.kind != ell::Kind::kRect && L.state == "live") {   // (live, but not seen: behind the camera, far away)
        els::WhyInput w;
        w.reach = reach;
        if (S.view.have_eye) {
            const me::ProjectResult p = me::project(S.view.view_proj, me::Vec3{cur.position[0], cur.position[1], cur.position[2]}, S.view.conv, S.view.rect);
            w.have_camera = true, w.in_front = p.status == me::ProjectStatus::kOk;
            w.distance = editor_logic::distance_between(S.view.eye, cur.position);
        }
        why = els::why_not_visible(w);
        if (!why.text.empty()) L.state = why.text, L.warn = true;
    }

    // ---- the name and the state ----
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kColours[(int)cur.source]), "%s", cur.name.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s, %s", ell::source_title(cur.source), ell::kind_name(cur.kind));
    if (L.warn) warn_line(L.state);
    else ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.6f, 1.0f), "%s", L.state.c_str());
    if (L.warn && !S.live.available() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", S.live.reason().c_str());
    if (!cur.user && cur.changed && in.state == 2) {   // (a light of the game changed: it shows after a map reload; the button is right here)
        ImGui::SameLine();
        reload_map_button();
    }
    if (why.frame) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Frame")) S.frame_req = FrameRequest{FrameRequest::kLight, 0, cur.id, -1};
    }
    if (cur.stale) warn_line("not applied");
    if (!cur.placed) warn_line("object missing");

    // ---- Where ----
    ImGui::SeparatorText("Where");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::DragFloat3("##pos", v.position, 0.05f, 0.0f, 0.0f, "%.2f")) std::copy(v.position, v.position + 3, ev.f), edit_selected(ell::Field::kPosition, ev);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Position; drag an arrow in the picture to move it (Ctrl for a tenth).");
    if (L.show_handle && (cur.source == ell::Source::kRig || cur.object)) {
        ImGui::Checkbox("Local axes", &S.gizmo_frame);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The handle's arrows follow the object's own axes, not the world's.");
    }
    if (L.show_move_to_click) {
        ImGui::SameLine();
        ImGui::Checkbox("To my click", &S.move_next_click);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The next click in the picture moves this light there.");
    }

    // ---- Look ----
    ImGui::SeparatorText("Look");
    if (user) {
        int k = cur.kind == ell::Kind::kSpot ? 1 : cur.kind == ell::Kind::kRect ? 2 : 0;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::Combo("##kind", &k, "Kind: point\0Kind: spot\0Kind: rectangle\0"))
            set_user_kind(cur.user_index, k == 1 ? me::LightKind::kSpot : k == 2 ? me::LightKind::kRectangle : me::LightKind::kPoint);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("A rectangle is saved but not lit in the game yet.");
    }
    if (scaled) {   // a colour is a colour: 0 to 1 (the game divides it by its luma: its size says nothing; the brightness is the intensity's)
        float shown[3];
        const float factor = els::normalise_colour(v.color, shown);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::ColorEdit3("##colpick", shown, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoLabel)) {
            float again[3];
            els::normalise_colour(shown, again);
            std::copy(again, again + 3, ev.f), edit_selected(ell::Field::kColor, ev);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Colour%s", factor > 1.0f ? ". The stored colour had a part above 1: shown divided by it; the game divides a colour by its luma, so its size changes nothing." : "");
    } else {
        colour_swatch(v.color, swatch_scale(v.color));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat3("##col", v.color, 0.01f, 0.0f, 0.0f, "%.3f")) std::copy(v.color, v.color + 3, ev.f), edit_selected(ell::Field::kColor, ev);
        if (ImGui::IsItemHovered()) {
            if (v.temperature > 0) ImGui::SetTooltip("Colour temperature %.0f K, the colour it gives.", (double)v.temperature);
            else ImGui::SetTooltip("Colour%s", cur.source >= ell::Source::kBakedPoint && cur.source <= ell::Source::kBakedRect ? " (times the intensity, as stored)" : "");
        }
    }
    if (L.show_brightness) {
        if (scaled) {
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
            if (ImGui::DragFloat("##int", &v.intensity, 1.0f, els::kMinIntensity, els::kMaxIntensity, "Brightness %.1f", ImGuiSliderFlags_Logarithmic)) ev.f[0] = v.intensity, edit_selected(ell::Field::kIntensity, ev);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The game's own unit, 1 to 1,000,000 on a log scale (Ctrl+click to type a number). The game derives the reach from it alone.");
            ImGui::SameLine();
            ImGui::TextColored(reach < els::kTooDimReach ? ImVec4(1.0f, 0.5f, 0.4f, 1.0f) : ImVec4(0.6f, 1.0f, 0.7f, 1.0f), "%.1f m", (double)reach);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How far the light reaches, as the game derives it.");
        } else {
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragFloat("##int", &v.intensity, 0.05f, 0.0f, 1e9f, "Brightness %.3f")) ev.f[0] = v.intensity, edit_selected(ell::Field::kIntensity, ev);
        }
    }
    if (L.show_reach) {
        float want = reach;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat("##reachm", &want, 0.05f, 0.1f, 1000.0f, "Reach %.2f m", ImGuiSliderFlags_Logarithmic)) ev.f[0] = els::intensity_for_reach(want, S.exposure), edit_selected(ell::Field::kIntensity, ev);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sets the brightness for this reach at the present exposure (%.5f).", (double)S.exposure);
    }
    if (L.show_size) {
        if (scaled) {
            float r = v.radius;
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
            if (ImGui::DragFloat("##radius", &r, 0.005f, els::kMinRadius, els::kMaxRadius, "Size %.2f m", ImGuiSliderFlags_AlwaysClamp)) ev.f[0] = els::clamp_radius(r), edit_selected(ell::Field::kRadius, ev);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The source's radius, 0.02 to 2 m. A point's brightness is divided by its square; the reach does not change.");
            if (cur.kind == ell::Kind::kPoint) {
                const float b = els::radius_brightness(v.radius);
                ImGui::SameLine();
                ImGui::TextColored(b < 0.25f ? ImVec4(1.0f, 0.5f, 0.4f, 1.0f) : ImVec4(0.8f, 0.8f, 0.8f, 1.0f), "x%.2f", (double)b);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Brightness against a 0.2 m source.");
            }
        } else {
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragFloat("##radius", &v.radius, 0.01f, 0.0f, 1e3f, "Size %.3f")) ev.f[0] = v.radius, edit_selected(ell::Field::kRadius, ev);
        }
    }
    if (L.show_direction) {
        float yaw, pitch;
        editor_gizmo::yaw_pitch_of(eg::from(v.direction), &yaw, &pitch);
        const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        ImGui::SetNextItemWidth(width);
        bool turned = ImGui::DragFloat("##yaw", &yaw, 0.5f, -180.0f, 180.0f, "Yaw %.1f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        turned |= ImGui::DragFloat("##pitch", &pitch, 0.5f, -90.0f, 90.0f, "Pitch %.1f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Direction as yaw and pitch, in degrees.");
        if (turned) {
            const eg::V nd = editor_gizmo::direction_of_yaw_pitch(yaw, pitch);
            ev.f[0] = nd.x, ev.f[1] = nd.y, ev.f[2] = nd.z;
            edit_selected(ell::Field::kDirection, ev);
        }
    }
    if (L.show_cone) {
        const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        ImGui::SetNextItemWidth(width);
        if (ImGui::DragFloat("##inner", &v.inner, 0.2f, 0.0f, 180.0f, "Cone in %.1f")) ev.f[0] = v.inner, edit_selected(ell::Field::kInner, ev);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat("##outer", &v.outer, 0.2f, 0.0f, 180.0f, "Cone out %.1f")) ev.f[0] = v.outer, edit_selected(ell::Field::kOuter, ev);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The cone's inner and outer angle, in degrees.");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat("##range", &v.range, 0.05f, 0.0f, 1e5f, "Fade %.2f m")) ev.f[0] = v.range, edit_selected(ell::Field::kRange, ev);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The distance over which the light fades in.");
    }
    if (cur.kind == ell::Kind::kRect) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat2("##ext", v.extent, 0.02f, 0.0f, 1e4f, "Size %.3f")) std::copy(v.extent, v.extent + 2, ev.f), edit_selected(ell::Field::kExtent, ev);
        if (user) {
            float roll = S.edits->lights[(size_t)cur.user_index].roll;
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragFloat("##roll", &roll, 0.5f, -360.0f, 360.0f, "Roll %.1f")) ev.f[0] = roll, edit_selected(ell::Field::kRoll, ev);
        }
    }

    // ---- Ray tracing (a light of yours only) ----
    if (L.show_ray_tracing) draw_rt_light_group(cur);

    // ---- the buttons, in one row ----
    ImGui::Spacing();
    ImGui::Separator();
    bool on = L.toggle.label == "Disable";
    if (user) {
        if (ImGui::SmallButton("Duplicate")) {
            const std::string id = ell::duplicate_user_light(S.edits, cur.id);
            edited("duplicated as " + id, cur.id);
            remerge();
            S.sel_id = id;
            return;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete")) {
            ell::delete_user_light(S.edits, cur.id);
            edited("deleted", cur.id);
            S.has_sel = false;
            remerge();
            return;
        }
        ImGui::SameLine();
    }
    if (ImGui::SmallButton(L.toggle.label.c_str())) ev.on = !on, edit_selected(ell::Field::kEnabled, ev);
    if (!user && cur.game_index >= 0 && S.edits && S.edits->find_override(S.game[(size_t)cur.game_index].key)) {   // (an override of a light of the game: back to the game's values)
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset")) {
            ell::reset_override(S.edits, S.game[(size_t)cur.game_index].key);
            edited("reset", cur.id);
            remerge();
            return;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to the game's values.");
    }

    // ---- More: the label, the condition, the frame ----
    if (ImGui::CollapsingHeader("More")) {
        if (user) {
            me::UserLight& u_light = S.edits->lights[(size_t)cur.user_index];
            char label[96];
            std::snprintf(label, sizeof label, "%s", u_light.label.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##label", "Label", label, sizeof label)) ev.text = label, edit_selected(ell::Field::kLabel, ev);
            char cond[96];
            std::snprintf(cond, sizeof cond, "%s", u_light.condition.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##cond", "Condition", cond, sizeof cond)) {
                u_light.condition = cond;
                edited("condition", cur.id);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Free text, for later: the state this light is on in.");
        }
        ImGui::TextDisabled("%s", cur.frame.c_str());
        ImGui::TextDisabled("%.2f  %.2f  %.2f", (double)cur.position[0], (double)cur.position[1], (double)cur.position[2]);
        if (cur.source == ell::Source::kRig && cur.game_index >= 0) {
            const ell::GameLight& rig = S.game[(size_t)cur.game_index];
            const ell::ObjectInfo* o = S.objects.find(rig.object);
            ImGui::TextDisabled("%s", o ? o->actor.c_str() : "object missing");
        }
    }
    (void)u;
}

const char* blend_name(uint8_t b) { return b == HOS_BLEND_BLENDED ? "blended" : b == HOS_BLEND_CUTOUT ? "cutout" : "opaque"; }

/// The beam's controls: the same for a rectangle light and an emissive mark. true: something changed
bool draw_beam_widgets(me::Beam* b) {
    bool changed = false;
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= ImGui::DragFloat("##spread", &b->spread, 0.5f, 0.0f, me::kMaxSpread, "Spread %.1f deg");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How widely the light scatters from the surface.");
    int mode = (int)b->mode;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##dmode", &mode, "Direction: normal\0Direction: tilted\0Direction: sun\0")) b->mode = (me::EmitMode)mode, changed = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Along the surface's normal, tilted from it, or toward the sun.");
    if (b->mode == me::EmitMode::kTilted) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= ImGui::DragFloat2("##tilt", b->tilt, 0.5f, -me::kMaxTilt, me::kMaxTilt, "Tilt %.1f deg");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toward the surface's u axis and toward its v axis, against its normal.");
    }
    int side = (int)b->side;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##side", &side, "Side: front\0Side: back\0Side: both\0")) b->side = (me::EmitSide)side, changed = true;
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= ImGui::DragFloat("##reach", &b->reach, 0.1f, 0.0f, 1000.0f, "Reach %.2f m");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("0: the physical falloff.");
    b->spread = std::min(std::max(b->spread, 0.0f), me::kMaxSpread), b->reach = std::max(b->reach, 0.0f);
    for (float& t : b->tilt) t = std::min(std::max(t, -me::kMaxTilt), me::kMaxTilt);
    return changed;
}

void draw_emissive_entry(me::Emissive& e, const MkwVkMapMaterial& mat, uint64_t object) {
    ImGui::PushID(&e);
    bool on = e.enabled;
    bool changed = ImGui::Checkbox("Casts light", &on);
    e.enabled = on;
    changed |= draw_emissive_main(e);
    changed |= draw_emissive_more(e, &mat);
    S.rt_mark = {true, object, e.material};
    if (ImGui::SmallButton("Remove")) {
        const std::string actor = e.actor, material = e.material;
        const uint64_t obj = e.object;
        ell::remove_emissive(S.edits, obj, actor, material);
        edited("emissive removed: " + material, obj ? me::detail::hash_text(obj) : actor);
        ImGui::PopID();
        return;
    }
    if (changed) edited("emissive " + e.material, e.object ? me::detail::hash_text(e.object) : e.actor);
    ImGui::PopID();
}

void draw_object_tab_body(float u, bool has_obj, uint64_t hash) {
    const auto it = has_obj ? S.objects.by_hash.find(hash) : S.objects.by_hash.end();
    if (!S.snap || it == S.objects.by_hash.end()) {
        ImGui::TextDisabled("Select an object for its materials, bones and a light of yours on it: a dot, or its box.");
        return;
    }
    const MkwVkMapObject& obj = S.snap->objects[it->second];
    const MkwVkMapModel* model = ell::object_model(S.snap, it->second);
    ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.5f, 1.0f), "%s", obj.actor);
    if (!model) {
        ImGui::TextDisabled("This object has no model.");
    } else if (model->reason[0]) {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Its model could not be read: %s", model->reason);
    } else {
        ImGui::TextWrapped("Model %s / %s: %u shapes, %u materials, %u bones", model->project, model->name, model->shape_count, model->material_count, model->bone_count);
        if (model->has_bound)
            ImGui::TextWrapped("Bound: %.2f %.2f %.2f to %.2f %.2f %.2f", (double)model->bound_min[0], (double)model->bound_min[1], (double)model->bound_min[2],
                               (double)model->bound_max[0], (double)model->bound_max[1], (double)model->bound_max[2]);
    }
    // ---- add a light here ----
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.8f, 1.0f), "Add a light here");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::Combo("##addkind", &S.add_kind, kKindNames, 3);
    ImGui::TextWrapped("On: %s", S.bone_pick.empty() ? "the object (at its bound's centre)" : ("the bone " + S.bone_pick + " (at its origin)").c_str());
    if (ImGui::Button("Add a light") && S.edits) {
        const std::string id = ell::add_user_light(S.edits, (me::LightKind)S.add_kind, hash, S.bone_pick, S.objects.find(hash), nullptr, S.exposure);
        edited("added on " + std::string(obj.actor) + (S.bone_pick.empty() ? "" : " bone " + S.bone_pick), id);
        remerge();
        S.has_sel = true, S.sel_source = ell::Source::kUser, S.sel_id = id, S.light_selected = S.scroll_pending = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("On the object")) S.bone_pick.clear();
    if (model && !model->reason[0]) {
        // ---- the materials ----
        ImGui::Separator();
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), "Materials (%u)", model->material_count);
        for (uint32_t i = 0; i < model->material_count; i++) {
            const MkwVkMapMaterial& m = model->materials[i];
            ImGui::PushID((int)i);
            char head[220];
            std::snprintf(head, sizeof head, "%s [%s]%s%s%s", m.name, blend_name(m.blend), m.by_option ? " option" : "", m.by_map ? " map" : "", m.by_values ? " values" : "");
            const bool node_open = ImGui::TreeNode(head);
            if (ImGui::IsItemHovered()) S.row_hover_object = hash, S.row_hover_material = m.name;   // (that material's surface is tinted in the picture)
            if (ImGui::IsItemClicked()) {   // (a click selects the surface and flies to it)
                int shape = -1;
                for (size_t k = 0; k < S.objects.info[it->second].shape_materials.size(); k++)
                    if (S.objects.info[it->second].shape_materials[k] == m.name) { shape = (int)k; break; }
                if (shape >= 0) note_surface(hash, shape, nullptr), S.frame_req = FrameRequest{FrameRequest::kSurface, hash, "", shape};
            }
            if (node_open) {
                ImGui::TextWrapped("Emission by the model's own data: option ns_enable_emission %s; emission map %s; values %s. These are three facts, not a verdict.",
                                   m.emission_option < 0 ? "not listed" : m.emission_option ? "on" : "off", m.by_map ? "bound" : "none", m.by_values ? "not at their defaults" : "at their defaults");
                for (uint32_t k = 0; k < m.emission_map_count; k++) ImGui::BulletText("%s: %s", m.emission_maps[k].name, m.emission_maps[k].texture);
                for (uint32_t k = 0; k < m.value_count; k++) {
                    const MkwVkMapParam& p = m.values[k];
                    if (p.kind == 4) ImGui::BulletText("%s = %.3g %.3g %.3g %.3g%s", p.name, (double)p.f[0], p.count > 1 ? (double)p.f[1] : 0.0, p.count > 2 ? (double)p.f[2] : 0.0,
                                                       p.count > 3 ? (double)p.f[3] : 0.0, p.nondefault ? " (not the default)" : "");
                    else ImGui::BulletText("%s = %d%s", p.name, p.i[0], p.nondefault ? " (not the default)" : "");
                }
                for (uint32_t k = 0; k < m.option_count; k++) ImGui::BulletText("%s = %s", m.options[k].key, m.options[k].value);
                if (S.edits) {
                    // (an entry drawn may be removed: each is looked for again after the one before)
                    me::Emissive* own = S.edits->find_emissive(hash, "", m.name);
                    if (own) draw_emissive_entry(*own, m, hash);
                    me::Emissive* actor = S.edits->find_emissive(0, obj.actor, m.name);
                    if (actor) draw_emissive_entry(*actor, m, hash);
                    own = S.edits->find_emissive(hash, "", m.name), actor = S.edits->find_emissive(0, obj.actor, m.name);
                    if (!own && ImGui::Button("Light cast into the scene, on this object")) {
                        ell::set_emissive(S.edits, hash, "", m.name, true, 1.0f, std::nullopt, "");
                        edited(std::string("emissive made: ") + m.name, me::detail::hash_text(hash));
                    }
                    if (!own) ImGui::SameLine();
                    if (!actor && ImGui::Button("...on every object of the actor")) {
                        ell::set_emissive(S.edits, 0, obj.actor, m.name, true, 1.0f, std::nullopt, "");
                        edited(std::string("emissive made: ") + m.name, obj.actor);
                    }
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        // ---- the bones ----
        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.6f, 0.9f, 1.0f, 1.0f), "Bones (%u)", model->bone_count);
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##bonefilter", S.bone_filter, sizeof S.bone_filter);
        std::vector<uint32_t> shown;
        for (uint32_t i = 0; i < model->bone_count; i++)
            if (editor_logic::filter_match(model->bones[i].name, S.bone_filter)) shown.push_back(i);
        const float line = ImGui::GetTextLineHeightWithSpacing();
        if (ImGui::BeginTable("bones", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit, ImVec2(0.0f, std::min((float)shown.size() + 1.0f, 8.0f) * line + 4.0f * u))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Bone", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Parent");
            ImGui::TableSetupColumn("Rest pose x y z");
            ImGui::TableHeadersRow();
            ImGuiListClipper clip;
            clip.Begin((int)shown.size());
            while (clip.Step())
                for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++) {
                    const MkwVkMapBone& b = model->bones[shown[(size_t)r]];
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::PushID(r);
                    if (ImGui::Selectable(b.name, S.bone_pick == b.name, ImGuiSelectableFlags_SpanAllColumns)) S.bone_pick = b.name;
                    ImGui::PopID();
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(b.parent >= 0 && (uint32_t)b.parent < model->bone_count ? model->bones[b.parent].name : "-");
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%.2f %.2f %.2f", (double)b.world[3], (double)b.world[7], (double)b.world[11]);
                }
            ImGui::EndTable();
        }
        // ---- the shapes ----
        if (ImGui::TreeNode("Shapes")) {
            for (uint32_t i = 0; i < model->shape_count; i++) {
                const MkwVkMapShape& s = model->shapes[i];
                const char* mat = s.material >= 0 && (uint32_t)s.material < model->material_count ? model->materials[s.material].name : "?";
                ImGui::BulletText("%s: material %s%s", s.name, mat, s.has_box ? "" : " (no box)");
            }
            ImGui::TreePop();
        }
    }
}

}  // namespace

// ============================ the interface ============================

void set_save_hook(void (*save)()) { S.save_hook = save; }

void on_snapshot(const MkwVkMapSnapshot* s, me::SceneEdits* edits, void (*changed)()) {
    S.snap = s, S.edits = edits, S.changed = changed;
    S.game.clear(), S.merged.clear(), S.report = ell::MergeReport{}, S.markers.clear(), S.counts = ell::LightMarkerCounts{};
    S.objects = ell::ObjectTable{};
    S.has_sel = false, S.bone_pick.clear();
    surface_release(&S.hover_surf), surface_release(&S.sel_surf), S.hover_surf_have = S.sel_have = false, S.scope_key.clear();
    for (MkwVkSurface& x : S.scope_surfs) surface_release(&x);
    S.scope_surfs.clear();
    S.hover_result = State::HoverResult::kNone, S.hover_asked = false;
    S.stale = true;
    if (!s) return;
    S.game = ell::game_lights(s);
    S.objects = ell::object_table(s);
    S.filters_stale = true;
    const auto lighting = s->lighting;
    logf("vk: map editor: lights: %s: %zu placed, %zu on objects, %zu baked points, %zu baked spots, %zu baked rectangles from the game; %zu lights, %zu overrides, %zu emissive entries in the file%s%s",
         s->scene, (size_t)(lighting ? lighting->placed_count : 0), (size_t)(lighting ? lighting->rig_count : 0), (size_t)(lighting ? lighting->baked_count[0] : 0),
         (size_t)(lighting ? lighting->baked_count[1] : 0), (size_t)(lighting ? lighting->baked_count[2] : 0), edits ? edits->lights.size() : 0, edits ? edits->overrides.size() : 0,
         edits ? edits->emissive.size() : 0, lighting && lighting->reason[0] ? "; the lighting was not read: " : "", lighting ? lighting->reason : "");
    if (edits) {
        remerge();
        for (const std::string& m : S.report.missing) logf("vk: map editor: lights: kept, not in the scene: %s", m.c_str());
        for (const std::string& m : S.report.stale) logf("vk: map editor: lights: stale: %s", m.c_str());
    }
}

// ============================ the lights live in the game ============================

namespace {

/// The host's live lights (version 39) as the planner's backend. Scene: the map's name
editor_live::Backend live_backend(const char* scene) {
    editor_live::Backend b;
    b.info = [scene](MkwVkLiveInfo* i) {
        if (!host || host->version < 39 || !host->live_info) return false;
        host->live_info(scene, i);
        return true;
    };
    b.queue = [scene](const std::string& name, int kind, const MkwVkLiveValues& v) { return host->live_queue(scene, name.c_str(), kind, &v) != 0; };
    b.take = [scene](int kind, std::string* name) {
        char buf[ML_NAME_MAX];
        if (!host->live_spare_take(scene, kind, buf, sizeof buf)) return false;
        return *name = buf, true;
    };
    b.release = [scene](const std::string& name) { host->live_spare_release(scene, name.c_str()); };
    b.read = [scene](const std::string& name, MkwVkLiveLight* l) { return host->live_read(scene, name.c_str(), l) != 0; };
    return b;
}

/// What the live module needs of a merged light, or nothing for a light the game's manager has no kind for
editor_live::Target live_target(const ell::ResolvedLight& l, const char* scene) {
    editor_live::Target t;
    t.id = l.id;
    t.origin = l.user ? editor_live::Origin::kUser : l.source == ell::Source::kPlaced ? editor_live::Origin::kShippedPlaced
               : l.source == ell::Source::kRig ? editor_live::Origin::kShippedRig : editor_live::Origin::kOther;
    if (l.user && l.object) {   // (a light fixed to a moving object is a rig light in the game: not live)
        const auto it = S.objects.by_hash.find(l.object);
        if (it != S.objects.by_hash.end() && S.snap && S.snap->objects[it->second].list != HOS_MAP_STATIC) t.origin = editor_live::Origin::kUserRig;
    }
    t.kind = !l.placed ? -1 : l.kind == ell::Kind::kPoint ? editor_live::kPoint : l.kind == ell::Kind::kSpot ? editor_live::kSpot : -1;
    t.enabled = l.enabled && !l.disabled_by_user;
    t.changed = l.changed;
    if (l.user) {
        char name[ML_NAME_MAX];
        if (ml_name_user(scene, l.id.c_str(), name, sizeof name, nullptr)) t.own_name = name;
    } else if (l.source == ell::Source::kPlaced) {
        t.own_name = l.key.key;
    }
    MkwVkLiveValues& v = t.values;
    std::memset(&v, 0, sizeof v);
    v.set = 1 | 2 | 4 | 8 | 16 | 32 | 64;
    v.intensity = l.local.intensity;
    for (int i = 0; i < 3; i++) v.color[i] = l.local.color[i], v.position[i] = l.position[i], v.direction[i] = l.direction[i];
    v.inner = l.local.inner, v.outer = l.local.outer, v.attenuation = l.local.range, v.radius = l.local.radius;
    return t;
}

/// Once a frame: the merged lights that are the user's, and the shipped ones the user changed, sent to the game's light objects as they change
void live_sync() {
    if (!S.snap || !S.snap->scene || !S.snap->scene[0] || !host || host->version < 39 || !host->live_info) return;
    ensure_merged();
    std::vector<editor_live::Target> targets;
    for (const ell::ResolvedLight& l : S.merged)
        if (l.user || l.changed) targets.push_back(live_target(l, S.snap->scene));
    const uint32_t generation = S.live.generation();
    const int loads = S.live.loads();
    S.live.run(targets, live_backend(S.snap->scene));
    if (S.live.loads() != loads) logf("vk: map editor: live lights: a map was loaded (generation %u -> %u): the objects are looked up again and the unsaved edits written again", generation, S.live.generation());
    if (!S.live.available() && !S.live_logged_off) S.live_logged_off = true, logf("vk: map editor: live lights: not available: %s", S.live.reason().c_str());
    if (S.live.available()) S.live_logged_off = false;
    if (S.live.available() && ++S.exposure_tick % 20 == 0)   // (the exposure scale of this place, from any light of ours the module can read)
        for (const ell::ResolvedLight& l : S.merged) {
            if (!l.user) continue;
            bool spare = false;
            const std::string object = S.live.object_of(l.id, &spare);
            MkwVkLiveLight r;
            if (!object.empty() && host->live_read(S.snap->scene, object.c_str(), &r) && r.found && r.exposure > 1e-6f && std::isfinite(r.exposure)) {
                if (!S.have_exposure || std::fabs(S.exposure - r.exposure) > 1e-5f) logf("vk: map editor: exposure scale of this place: %.5f (a new light reaches about %.0f m with intensity %.0f)", (double)r.exposure, (double)els::kDefaultReach, (double)els::default_intensity(r.exposure));
                if (!S.have_exposure && S.edits) {   // (the first read: a light made before it carries the stand-in intensity: made right now, still untouched, it gets the right one)
                    const float standin = els::default_intensity(els::kDefaultExposure);
                    for (me::UserLight& u : S.edits->lights)
                        if (std::fabs(u.intensity - standin) <= 1e-4f * standin) u.intensity = els::default_intensity(r.exposure), logf("vk: map editor: light %s: the default intensity made again for the exposure read (%.0f)", u.id.c_str(), (double)u.intensity), S.stale = true;
                }
                S.exposure = r.exposure, S.have_exposure = true;
                break;
            }
        }
}

}  // namespace

void frame(const View& v) {
    S.view = v;
    log_cal_if_changed();
    S.markers.clear();
    S.counts = ell::LightMarkerCounts{};
    if (!S.snap || !v.have_eye) return;
    ensure_merged();
    live_sync();
    S.markers = ell::select_light_markers(S.merged, S.kinds_on, v.view_proj, v.eye, v.marker_distance, v.conv, v.rect, ell::kMaxLightMarkers, &S.counts);
}

namespace {

// ---- the move handle: three arrows at the selected light's world position ----
struct Handle {
    eg::V origin;
    eg::V axis[3];       // unit, in the world
    float length = 0;    // of an arrow, in metres
    ImVec2 from, tip[3]; // on the picture
    bool framed = false; // the light's values are in an object's or a bone's frame
    eg::Pose pose;
    bool has_bone = false;
    float bone[12] = {0};
};

/// The fixing frame of a light (its object's placement and the bone's rest pose): false for a light in the world's own
bool frame_of(const ell::ResolvedLight& l, eg::Pose* pose, bool* has_bone, float bone[12]) {
    *has_bone = false;
    if (l.source == ell::Source::kRig && l.game_index >= 0 && (size_t)l.game_index < S.game.size()) {
        const ell::GameLight& g = S.game[(size_t)l.game_index];
        *pose = g.pose;
        if (g.has_bone_pose) *has_bone = true, std::copy(g.bone_world, g.bone_world + 12, bone);
        return true;
    }
    if (l.user && l.object && S.edits && l.user_index >= 0 && (size_t)l.user_index < S.edits->lights.size()) {
        const ell::ObjectInfo* o = S.objects.find(l.object);
        if (!o) return false;
        *pose = o->pose;
        const std::string& name = S.edits->lights[(size_t)l.user_index].anchor.bone;
        if (!name.empty() && o->bone)
            if (const float* b = o->bone(name)) *has_bone = true, std::copy(b, b + 12, bone);
        return true;
    }
    return false;
}

bool handle_of(const View& v, Handle* h) {
    const ell::ResolvedLight* l = selected();
    if (!l || !l->placed || !v.have_eye) return false;
    h->origin = v3(l->position);
    h->framed = frame_of(*l, &h->pose, &h->has_bone, h->bone);
    if (S.gizmo_frame && h->framed) editor_gizmo::frame_axes(h->pose, S.rot, h->has_bone ? h->bone : nullptr, h->axis);
    else h->axis[0] = {1, 0, 0}, h->axis[1] = {0, 1, 0}, h->axis[2] = {0, 0, 1};
    h->length = std::max(0.25f, 0.14f * editor_logic::distance_between(v.eye, l->position));
    if (!project_point(v, h->origin, &h->from)) return false;
    for (int i = 0; i < 3; i++)
        if (!project_point(v, eg::add(h->origin, eg::mul(h->axis[i], h->length)), &h->tip[i])) return false;
    return true;
}

/// The arrow nearest to a pixel within the grab distance
bool handle_hit(const View& v, const Handle& h, float x, float y, int* axis) {
    const float reach = kHandlePixels * v.picture_h / 720.0f;
    float best = reach + 1.0f;
    for (int i = 0; i < 3; i++) {
        const float d = editor_gizmo::point_segment_distance(x, y, h.from.x, h.from.y, h.tip[i].x, h.tip[i].y);
        if (d <= reach && d < best) best = d, *axis = i;
    }
    return best <= reach;
}

/// The mouse ray through a pixel of the picture
bool ray_at(const View& v, float x, float y, eg::V* origin, eg::V* dir) {
    me::PickInput in;
    in.x = x, in.y = y, in.rect = v.rect, in.conv = v.conv, in.view_proj = v.view_proj;
    const me::PickResult r = me::pick(in);
    if (!r.inside || !r.has_ray) return false;
    *origin = {r.ray_origin.x, r.ray_origin.y, r.ray_origin.z};
    *dir = {r.ray_dir.x, r.ray_dir.y, r.ray_dir.z};
    return true;
}

void draw_handle(ImDrawList* dl, const View& v) {
    Handle h;
    if (!handle_of(v, &h)) return;
    static const ImU32 colours[3] = {IM_COL32(255, 70, 70, 255), IM_COL32(90, 255, 90, 255), IM_COL32(90, 150, 255, 255)};
    int hot = S.drag.active ? S.drag_axis : -1;
    if (hot < 0 && v.cursor) handle_hit(v, h, v.cursor_x, v.cursor_y, &hot);
    for (int i = 0; i < 3; i++) {
        const ImU32 c = hot == i ? IM_COL32(255, 255, 80, 255) : colours[i];
        const ImVec2 d(h.tip[i].x - h.from.x, h.tip[i].y - h.from.y);
        const float len = std::sqrt(d.x * d.x + d.y * d.y);
        dl->AddLine(h.from, h.tip[i], IM_COL32(0, 0, 0, 200), 5.0f);
        dl->AddLine(h.from, h.tip[i], c, 3.0f);
        if (len > 1.0f) {
            const ImVec2 u(d.x / len, d.y / len), n(-u.y, u.x);
            const float s = std::max(6.0f, v.picture_h * 0.011f);
            dl->AddTriangleFilled(h.tip[i], ImVec2(h.tip[i].x - u.x * 2 * s + n.x * s, h.tip[i].y - u.y * 2 * s + n.y * s),
                                  ImVec2(h.tip[i].x - u.x * 2 * s - n.x * s, h.tip[i].y - u.y * 2 * s - n.y * s), c);
        }
    }
    dl->AddCircleFilled(h.from, 4.0f, IM_COL32(255, 255, 255, 255));
}

/// The object whose box is under the cursor: faint, with its name by the cursor, before any click
/// The tag beside the cursor: on a dark plate (readable over the game's own overlay), inside the free part of the picture (never under the editor's panel, at its edges flipped to the
/// cursor's other side), cut in the middle when long (the card has the full names)
void draw_tag(ImDrawList* dl, const View& v, const std::string& full, float cx, float cy) {
    const ect::Rect picture{(float)v.rect.x, (float)v.rect.y, (float)(v.rect.x + v.rect.w), (float)(v.rect.y + v.rect.h)};
    ect::Rect panel{};
    bool active = false;
    if (ImGuiWindow* w = ImGui::FindWindowByName("Map editor"))
        if (w->WasActive && !w->Hidden && !w->Collapsed) panel = {w->Pos.x, w->Pos.y, w->Pos.x + w->Size.x, w->Pos.y + w->Size.y}, active = true;
    const ect::Rect free = ect::free_rect(picture, panel, active);
    std::string text = full;
    size_t chars = full.size();
    const float limit = (free.x1 - free.x0) * 0.6f - 12.0f;
    while (chars > 12 && ImGui::CalcTextSize(text.c_str()).x > limit) chars = chars * 9 / 10, text = ect::shorten_middle(full, chars);
    const ImVec2 size = ImGui::CalcTextSize(text.c_str());
    const ect::Vec at = ect::place_tag(free, {cx, cy}, {size.x + 8.0f, size.y + 4.0f});
    if (!claim_label(at.x, at.y, text.c_str(), true)) return;
    dl->AddRectFilled(ImVec2(at.x, at.y), ImVec2(at.x + size.x + 8.0f, at.y + size.y + 4.0f), IM_COL32(8, 8, 12, 228), 3.0f);
    label_at(dl, ImVec2(at.x + 4.0f, at.y + 2.0f), text.c_str(), IM_COL32(255, 255, 255, 255));
}

void draw_hover(ImDrawList* dl, const View& v) {
    float cx = -1, cy = -1;
    if (S.hover_fake) cx = S.hover_x, cy = S.hover_y;
    else if (v.cursor) cx = v.cursor_x, cy = v.cursor_y;
    else return;
    if (!v.have_eye || S.drag.active || covered(cx, cy)) return void(S.hover_want = false);
    S.hover_want = true, S.hover_wx = cx, S.hover_wy = cy;
    if (S.hover_result == State::HoverResult::kOwner && S.hover_object < S.snap->count) {   // (what the click would select: the depth point's owner)
        if (S.hover_surf_have) draw_surface(dl, v, S.hover_surf, IM_COL32(120, 200, 255, 70), IM_COL32(200, 240, 255, 255));   // (the piece, from the mesh)
        else if (eg::longest_side(S.hover_box) > kTintMaxSide) draw_surface_mark(dl, v, S.hover_point, IM_COL32(180, 230, 255, 240));
        else draw_box_tint(dl, v, S.hover_box, IM_COL32(120, 200, 255, 60), IM_COL32(180, 230, 255, 230));
        const ell::ObjectInfo& ho = S.objects.info[S.hover_object];
        std::string tag = std::string(S.snap->objects[S.hover_object].actor) + (S.hover_shape >= 0 && (size_t)S.hover_shape < ho.shape_materials.size() && !ho.shape_materials[(size_t)S.hover_shape].empty() ? "  |  " + ho.shape_materials[(size_t)S.hover_shape] : std::string());
        if (!S.hover_see.empty()) tag += "  |  " + S.hover_see;
        if (S.hover_surf_have && S.hover_surf.piece_count > 1) tag += "  |  piece " + std::to_string(S.hover_surf.piece + 1) + " of " + std::to_string(S.hover_surf.piece_count);
        else if (!S.hover_surf_have && S.hover_shape >= 0) tag += "  |  (box: " + (S.hover_why.empty() ? std::string("the geometry of this shape cannot be read yet") : S.hover_why) + ")";
        draw_tag(dl, v, tag, cx, cy);
        return;
    }
    eg::V o, d;
    if (!ray_at(v, cx, cy, &o, &d)) return;
    const std::vector<BoxRef> boxes = object_boxes(v, v.marker_distance, 4000);
    std::vector<eg::Obb> obbs;
    for (const BoxRef& b : boxes) obbs.push_back(b.box);
    const auto hit = eg::pick_box(o, d, obbs, std::max(v.marker_distance * 2.0f, 50.0f));
    if (!hit) return;
    draw_box(dl, v, boxes[hit->index].box, IM_COL32(255, 255, 255, 110), 1.2f);
    draw_tag(dl, v, S.snap->objects[boxes[hit->index].object].actor, cx, cy);
}

/// The distance the drag has moved the light along its arrow, applied: a world step turned into the light's offset in its frame
void apply_drag(float distance) {
    const eg::V d = eg::mul(S.drag.axis, distance);
    eg::V local = d;
    if (S.drag_framed && !editor_gizmo::local_delta_for_world(S.drag_pose, S.rot, S.drag_has_bone ? S.drag_bone : nullptr, d, &local)) return;
    ell::EditValue ev;
    ev.f[0] = S.drag_start_local.x + local.x, ev.f[1] = S.drag_start_local.y + local.y, ev.f[2] = S.drag_start_local.z + local.z;
    if (edit_selected(ell::Field::kPosition, ev, true)) S.drag_distance = distance, S.drag_moved = true;
}

}  // namespace

namespace {

/// The selected light moved so that it is at a world point (its offset in the frame it is fixed in, from the frame's inverse)
bool move_selected_to(const float world[3], const char* how) {
    const ell::ResolvedLight* l = selected();
    if (!l || !S.edits) return false;
    eg::Pose pose;
    bool has_bone = false;
    float bone[12];
    eg::V local = v3(world);
    if (frame_of(*l, &pose, &has_bone, bone) && !editor_gizmo::local_for_world_point(pose, S.rot, has_bone ? bone : nullptr, v3(world), &local)) return false;
    ell::EditValue ev;
    ev.f[0] = local.x, ev.f[1] = local.y, ev.f[2] = local.z;
    const bool ok = edit_selected(ell::Field::kPosition, ev);
    if (ok) logf("vk: map editor: light moved to the clicked point (%s): %.3f %.3f %.3f", how, (double)world[0], (double)world[1], (double)world[2]);
    return ok;
}

/// The smallest box that holds a world point (5 cm of slack), of the objects with a model bound: the object a light "at the point" is fixed to
const ell::ObjectInfo* object_holding(eg::V p, uint64_t* hash) {
    const PointOwner own = owner_of_point(p, 0.05f, 0.0f);
    if (!own.found) return nullptr;
    *hash = S.snap->objects[own.object].hash;
    return &S.objects.info[own.object];
}

/// "Add a light at the clicked point": in the world, or fixed to the object whose box holds the point (its offset through the object's inverse)
bool add_light_at_pick(bool on_object, me::LightKind kind) {
    if (!S.pick_has || !S.edits) return false;
    uint64_t hash = 0;
    const ell::ObjectInfo* o = on_object ? object_holding(v3(S.pick_point), &hash) : nullptr;
    std::string id;
    if (o) {
        eg::V local;
        if (!editor_gizmo::local_for_world_point(o->pose, S.rot, nullptr, v3(S.pick_point), &local)) return false;
        id = ell::add_user_light(S.edits, kind, hash, "", o, nullptr, S.exposure);
        S.edits->lights.back().position[0] = local.x, S.edits->lights.back().position[1] = local.y, S.edits->lights.back().position[2] = local.z;
    } else {
        id = ell::add_user_light(S.edits, kind, 0, "", nullptr, S.pick_point, S.exposure);
    }
    edited(std::string("added at the clicked point (") + (S.pick_exact ? "exact" : "approximate") + (o ? ", on " + o->actor : ", in the world") + ")", id);
    remerge();
    S.has_sel = true, S.sel_source = ell::Source::kUser, S.sel_id = id, S.light_selected = S.scroll_pending = true;
    return true;
}

}  // namespace

void set_pick(const float p[3], bool exact) {
    std::copy(p, p + 3, S.pick_point), S.pick_has = true, S.pick_exact = exact;
    if (exact && S.refine_pending && S.has_sel && S.sel_source == S.refine_source && S.sel_id == S.refine_id) {   // (the exact point replaces the approximate one a move used)
        move_selected_to(S.pick_point, "exact, refining the approximate");
    }
    if (exact) S.refine_pending = false;
}

bool pick(float p[3], bool* exact) {
    if (!S.pick_has) return false;
    std::copy(S.pick_point, S.pick_point + 3, p);
    *exact = S.pick_exact;
    return true;
}

bool take_hover_pixel(float* x, float* y) {
    if (!S.hover_want) return S.hover_asked = false, false;
    if (S.hover_asked && std::fabs(S.hover_wx - S.hover_ax) + std::fabs(S.hover_wy - S.hover_ay) < 2.0f) return false;
    S.hover_asked = true, S.hover_ax = *x = S.hover_wx, S.hover_ay = *y = S.hover_wy;
    return true;
}

// ============================ see-through surfaces: water, translucent glass, decals write no depth ============================

struct SeeHit {
    float t = 0;
    uint32_t object = 0;
    int slot = -1, cls = 0, piece = -1;
    bool mesh = true;
    std::string why;
    float point[3] = {0, 0, 0};
};

const char* seethrough_word(int cls) { return cls == ef::kWater ? "water" : cls == ef::kDecal ? "decal" : "translucent"; }

/// The see-through surfaces the cursor's ray meets in front of the solid point (`solid` null: a click on the sky, out to 400 m): shapes of the water, translucent and decal classes (the host's
/// class, never a name) that the filters leave on, whose boxes the ray enters, at most 24 of them; each one's triangles tested by the mesh reader (its cache), a shape with no mesh by its box
std::vector<SeeHit> see_through_hits(float px, float py, const float* solid, std::string* summary = nullptr) {
    std::vector<SeeHit> out;
    size_t n_shapes = 0, n_water = 0, n_decal = 0, n_translucent = 0, n_flat = 0;
    if (!S.snap || !S.view.have_eye || !host || host->version < 45 || !host->editor_ray) return out;
    eg::V o{S.view.eye.x, S.view.eye.y, S.view.eye.z}, d;
    float limit = 400.0f;
    if (solid) {
        const eg::V to = eg::sub(v3(solid), o);
        limit = eg::length(to);
        if (!(limit > 1e-3f)) return out;
        d = eg::mul(to, 1.0f / limit);
    } else {
        eg::V o2;
        if (!ray_at(S.view, px, py, &o2, &d)) return out;
        o = o2;
        const float len = eg::length(d);
        if (!(len > 1e-6f)) return out;
        d = eg::mul(d, 1.0f / len);
    }
    struct Cand {
        float t0;
        uint32_t object;
        size_t slot;
    };
    std::vector<Cand> cands;
    for (uint32_t i = 0; i < S.objects.info.size(); i++) {
        const ell::ObjectInfo& info = S.objects.info[i];
        if (info.model_project.empty() || !object_visible(info)) continue;
        for (size_t k = 0; k < info.shapes.size() && k < info.shape_class.size(); k++) {
            if (!ist::candidate(S.filters, info.object_class, info.shape_class[k], k < info.shape_emissive.size() && info.shape_emissive[k])) continue;
            n_shapes++;
            eg::Obb b = eg::model_box_to_world(info.pose, S.rot, info.shapes[k]);
            if (!ist::usable_half(b.half.x, b.half.y, b.half.z)) continue;   // (a flat box, a water plane's, is usable: it is inflated below)
            n_flat += b.half.y < 1e-4f || b.half.x < 1e-4f || b.half.z < 1e-4f;
            b.half = {b.half.x + ist::kBoxMargin, b.half.y + ist::kBoxMargin, b.half.z + ist::kBoxMargin};
            float t0 = 0, t1 = 0;
            if (eg::ray_obb(o, d, b, &t0, &t1) && t1 > 0 && std::max(t0, 0.0f) < limit) {
                cands.push_back({std::max(t0, 0.0f), i, k});
                const int cls = info.shape_class[k];
                (cls == ef::kWater ? n_water : cls == ef::kDecal ? n_decal : n_translucent)++;
            }
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.t0 < b.t0; });
    if (cands.size() > 24) cands.resize(24);
    const float org[3] = {o.x, o.y, o.z}, dir[3] = {d.x, d.y, d.z};
    const auto began = std::chrono::steady_clock::now();   // (a time budget: each shape may load its mesh from the file layer)
    for (const Cand& c : cands) {
        if (std::chrono::steady_clock::now() - began > std::chrono::milliseconds(25)) break;
        const ell::ObjectInfo& info = S.objects.info[c.object];
        float xf[12];
        model_xf(info, xf);
        float t = 0, pt[3] = {0, 0, 0};
        int piece = -1;
        char why[96] = "";
        const int r = host->editor_ray(info.model_project.c_str(), info.model_name.c_str(), info.shape_index[c.slot], xf, org, dir, &t, &piece, pt, why);
        SeeHit h;
        h.object = c.object, h.slot = (int)c.slot, h.cls = info.shape_class[c.slot];
        if (r == 1 && t < limit - ist::kInFront) {
            h.t = t, h.piece = piece, h.mesh = true;
            std::copy(pt, pt + 3, h.point);
            out.push_back(std::move(h));
        } else if (r < 0 && c.t0 < limit - ist::kInFront) {   // (no mesh to test: the shape's box stands in, and says why)
            h.t = c.t0, h.mesh = false, h.why = why;
            h.point[0] = org[0] + dir[0] * c.t0, h.point[1] = org[1] + dir[1] * c.t0, h.point[2] = org[2] + dir[2] * c.t0;
            out.push_back(std::move(h));
        }
    }
    std::sort(out.begin(), out.end(), [](const SeeHit& a, const SeeHit& b) { return a.t < b.t; });
    if (summary) {
        char t[400];
        std::snprintf(t, sizeof t, "%zu see-through shapes in the scene (%zu flat), %zu entered by the ray (water %zu, translucent %zu, decal %zu), %zu hit in front of the %s", n_shapes, n_flat, cands.size(), n_water, n_translucent, n_decal,
                      out.size(), solid ? "solid point" : "sky");
        *summary = t;
        for (const SeeHit& h : out) *summary += "; " + S.objects.info[h.object].actor + " " + seethrough_word(h.cls) + " at " + std::to_string(h.t).substr(0, 6) + " m" + (h.mesh ? "" : " (box: " + h.why + ")");
    }
    return out;
}

/// The hover shows a see-through hit: its piece (or its box), and the tag's words
void hover_from_hit(const SeeHit& h) {
    const ell::ObjectInfo& o = S.objects.info[h.object];
    S.hover_result = State::HoverResult::kOwner, S.hover_object = h.object, S.hover_shape = h.slot, S.hover_point = v3(h.point);
    S.hover_box = eg::model_box_to_world(o.pose, S.rot, o.shapes[(size_t)h.slot]);
    surface_release(&S.hover_surf);
    S.hover_surf_have = h.mesh && fetch_surface(o, (size_t)h.slot, h.piece >= 0 ? h.piece : -1, v3(h.point), &S.hover_surf) && S.hover_surf.tri_count > 0;
    S.hover_see = std::string(seethrough_word(h.cls)) + (h.mesh ? ": see-through, another click goes through" : " (see-through; drawn as its box: " + h.why + "), another click goes through");
}

/// A click at (x, y): the see-through surface it takes, or none (the solid surface). The cycle steps with each click at the same place
bool pick_see_through(float x, float y, const float* solid, uint64_t* hash, std::string* actor, float* distance, std::string* shape) {
    std::string summary;
    const std::vector<SeeHit> hits = see_through_hits(x, y, solid, &summary);
    const int step = ist::advance(&S.st_cycle, x, y, (int)hits.size());
    logf("vk: map editor: see-through test at (%.0f, %.0f): %s; this click takes step %d of %zu", (double)x, (double)y, summary.c_str(), step + 1, hits.size() + 1);
    if (step >= (int)hits.size()) return false;
    const SeeHit& h = hits[(size_t)step];
    const ell::ObjectInfo& o = S.objects.info[h.object];
    *hash = S.snap->objects[h.object].hash, *actor = o.actor, *distance = h.t;
    *shape = (size_t)h.slot < o.shape_names.size() ? o.shape_names[(size_t)h.slot] : std::string();
    *shape += std::string(" (see-through ") + seethrough_word(h.cls) + ", click " + std::to_string(step + 1) + " of " + std::to_string(hits.size() + 1) + ")";
    note_surface(*hash, h.slot, h.point);
    set_pick(h.point, true);
    return true;
}

void hover_depth(bool surface, const float point[3]) {
    S.hover_result = State::HoverResult::kNoDepth;
    surface_release(&S.hover_surf), S.hover_surf_have = false;
    S.hover_point = v3(point);
    S.hover_see.clear();
    if (S.snap && S.view.have_eye) {   // (see-through surfaces write no depth: the ray is tested against them, the nearest in front of the solid point is what the cursor is on)
        const std::vector<SeeHit> hits = see_through_hits(S.hover_wx, S.hover_wy, surface ? point : nullptr);
        const int step = ist::shown_step(S.st_cycle, S.hover_wx, S.hover_wy, (int)hits.size());
        if (step < (int)hits.size()) return hover_from_hit(hits[(size_t)step]);
    }
    if (!surface || !S.snap) return;
    PointOwner own;
    MkwVkSurface by_mesh{};   // (zeroed: surface_release reads its pointers)
    std::string why;
    const bool meshed = mesh_owner_of_point(v3(point), &own, &by_mesh, &why);   // (the surface by its triangles first)
    S.hover_why = why;
    if (!meshed && why.find("time budget") != std::string::npos) S.hover_asked = false;   // (not all looked at: the next frame asks again, the meshes read so far are kept)
    if (!meshed) own = owner_of_point(v3(point), kPointSlack, kPointTolerance);   // (the click's rule)
    if (!own.found) return;
    if (meshed) {   // (the shape's box for the fallback drawing, and the surface itself)
        const eg::Obb b = eg::model_box_to_world(S.objects.info[own.object].pose, S.rot, S.objects.info[own.object].shapes[(size_t)own.model_shape]);
        S.hover_result = State::HoverResult::kOwner, S.hover_object = own.object, S.hover_box = b, S.hover_shape = own.model_shape;
        surface_release(&S.hover_surf), S.hover_surf = by_mesh, S.hover_surf_have = true;
        return;
    }
    const std::vector<eg::Obb> boxes = world_boxes_of(S.objects.info[own.object]);
    if (own.shape >= boxes.size()) return;
    S.hover_result = State::HoverResult::kOwner, S.hover_object = own.object, S.hover_box = boxes[own.shape], S.hover_shape = own.model_shape;
    surface_release(&S.hover_surf);   // (the piece under the cursor, from the mesh: the shape's box stands in when there is none)
    S.hover_surf_have = own.model_shape >= 0 && fetch_surface(S.objects.info[own.object], (size_t)own.model_shape, -2, v3(point), &S.hover_surf) && S.hover_surf.tri_count > 0;
    if (!S.hover_surf_have && why.empty() && S.hover_surf.reason[0]) S.hover_why = S.hover_surf.reason;
    if (S.hover_surf_have) S.hover_why.clear();
}

bool object_at_cursor(float x, float y, uint64_t* hash, std::string* actor, float* distance, std::string* shape) {
    return S.snap && pick_see_through(x, y, nullptr, hash, actor, distance, shape);   // (a click on the sky: water at the horizon, a beam of glass)
}

bool object_at_point(const float p[3], uint64_t* hash, std::string* actor, bool* inside, float* distance, std::string* shape) {
    if (!S.snap) return false;
    if (pick_see_through(S.last_click_x, S.last_click_y, p, hash, actor, distance, shape)) return *inside = true, true;   // (a see-through surface in front of the solid point)
    PointOwner own;
    MkwVkSurface by_mesh{};   // (zeroed: surface_release reads its pointers)
    std::string why;
    eg::V hit = v3(p);
    const bool meshed = mesh_owner_of_point(v3(p), &own, &by_mesh, &why, &hit);   // (what is under the point by its triangles: the pane, not the wall's box around it)
    surface_release(&by_mesh);
    if (!meshed) logf("vk: map editor: pick: no mesh surface at the point (%s): the box owner stands in", why.c_str());
    if (!meshed) own = owner_of_point(v3(p), kPointSlack, kPointTolerance);
    if (!own.found) return false;
    const ell::ObjectInfo& o = S.objects.info[own.object];
    *hash = S.snap->objects[own.object].hash, *actor = o.actor, *inside = own.inside, *distance = own.distance;
    const float hp[3] = {hit.x, hit.y, hit.z};
    note_surface(*hash, own.model_shape, meshed ? hp : p);   // (the surface the point is on: the material of that shape, the piece the ray hit)
    *shape = own.shape < o.shape_names.size() && o.shapes.size() == o.shape_names.size() ? o.shape_names[own.shape] : std::string("(the model's bound)");
    return true;
}

const char* ray_actor() { return S.ray_actor.c_str(); }

void depth_arrived(float x, float y, bool surface, const float point[3]) {
    if (!S.depth_actor_on) return;
    S.depth_actor_on = false;
    const auto it = S.objects.by_hash.find(S.depth_actor_hash);
    if (it == S.objects.by_hash.end() || !S.objects.info[it->second].has_bound) return;
    const ell::ObjectInfo& o = S.objects.info[it->second];
    if (!surface) return void(logf("vk: map editor: depth check on %s: no surface at (%.0f, %.0f)", o.actor.c_str(), (double)x, (double)y));
    const eg::Obb box = eg::object_obb(o.pose, S.rot, o.bound_min, o.bound_max);
    eg::Obb slack = box;
    slack.half = {box.half.x + 0.03f, box.half.y + 0.03f, box.half.z + 0.03f};
    eg::V ro, rd;
    float near_d = -1, far_d = -1, t0 = 0, t1 = 0;
    if (ray_at(S.view, x, y, &ro, &rd) && eg::ray_obb(ro, rd, box, &t0, &t1)) {
        near_d = eg::length(eg::sub(v3(point), eg::add(ro, eg::mul(rd, t0)))), far_d = eg::length(eg::sub(v3(point), eg::add(ro, eg::mul(rd, t1))));
    }
    logf("vk: map editor: depth check on %s: the point %.3f %.3f %.3f is %s its box (3 cm of slack); %.3f m from the ray's entry on the box, %.3f m from its exit (-1: the ray misses the box)",
         o.actor.c_str(), (double)point[0], (double)point[1], (double)point[2], eg::point_in_obb(v3(point), slack) ? "INSIDE" : "OUTSIDE", (double)near_d, (double)far_d);
}

bool take_pending_depth(float* x, float* y) {
    const bool was = S.depth_pending;
    S.depth_pending = false;
    *x = S.depth_x, *y = S.depth_y;
    return was;
}

void draw_pick_actions() {
    if (!S.snap) return;
    ImGui::BeginDisabled(!S.pick_has);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::Combo("##pickkind", &S.add_kind, kKindNames, 3);
    if (ImGui::Button("Add a light at the clicked point (world)")) add_light_at_pick(false, (me::LightKind)S.add_kind);
    if (ImGui::Button("Add a light there, on the object holding it")) add_light_at_pick(true, (me::LightKind)S.add_kind);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!S.has_sel);
    if (ImGui::Checkbox("Move the selected light to the next click", &S.move_next_click)) {}
    ImGui::EndDisabled();
}

bool gizmo_press(float x, float y, const View& v) {
    Handle h;
    int axis = 0;
    if (S.drag.active || !handle_of(v, &h) || !handle_hit(v, h, x, y, &axis)) return false;
    eg::V o, d;
    const ell::ResolvedLight* l = selected();
    if (!l || !ray_at(v, x, y, &o, &d) || !S.drag.begin(o, d, h.origin, h.axis[axis], v.fine)) return false;
    S.drag_axis = axis, S.drag_framed = h.framed, S.drag_pose = h.pose, S.drag_has_bone = h.has_bone;
    std::copy(h.bone, h.bone + 12, S.drag_bone);
    S.drag_start_local = v3(l->local.position), S.drag_distance = 0, S.drag_moved = false;
    return true;
}

void gizmo_update(const View& v, bool held) {
    if (!S.drag.active) return;
    if (!held) {
        S.drag.active = false;
        if (S.drag_moved)
            if (const ell::ResolvedLight* l = selected())
                logf("vk: map editor: light moved: %s by %.3f m along %c (%s axes%s): now at %.3f %.3f %.3f in the world, %.3f %.3f %.3f in its frame", l->id.c_str(), (double)S.drag_distance,
                     "xyz"[S.drag_axis], S.gizmo_frame ? "the frame's" : "the world's", v.fine ? ", fine" : "", (double)l->position[0], (double)l->position[1], (double)l->position[2],
                     (double)l->local.position[0], (double)l->local.position[1], (double)l->local.position[2]);
        return;
    }
    eg::V o, d;
    float distance;
    if (v.cursor && ray_at(v, v.cursor_x, v.cursor_y, &o, &d) && S.drag.update(o, d, v.fine, &distance)) apply_drag(distance);
}

void begin_labels() { if (S.edit_pending && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) flush_edit_log(); S.labels.reset(), S.row_hover_object = 0, S.row_hover_material.clear(), S.row_hover_light.clear(), S.row_hover_slots.clear(), S.emit.hover_mark = -1; }

bool claim_label(float x, float y, const char* text, bool force) {
    const ImVec2 size = ImGui::CalcTextSize(text);
    return S.labels.place(x, y, size.x, size.y, force);
}

/// The scene's sun direction (the way its light travels): the first directional light of the environment, when the snapshot has one
bool scene_sun(eg::V* out) {
    const MkwVkMapLighting* l = S.snap ? S.snap->lighting : nullptr;
    if (!l) return false;
    for (uint32_t i = 0; i < l->env_light_count; i++)
        if (l->env_lights[i].kind == 1 && eg::length(v3(l->env_lights[i].direction)) > 1e-6f) return *out = v3(l->env_lights[i].direction), true;
    return false;
}

/// A beam from an emitting face as lines: for the side asked (front, back or both), along its direction, opening by the spread. false when the sun was
/// asked for and the scene has none: the normal is drawn (S.rt_note says so)
void draw_beam(ImDrawList* dl, const View& v, const eg::EmitFace& face, const me::Beam& b, ImU32 colour) {
    eg::V sun;
    const bool has_sun = scene_sun(&sun);
    const eg::EmitFace faces[2] = {b.side == me::EmitSide::kBack ? eg::flipped(face) : face, eg::flipped(face)};
    const int count = b.side == me::EmitSide::kBoth ? 2 : 1;
    for (int k = 0; k < count; k++) {
        const eg::BeamDirection d = eg::beam_direction(faces[k], b.mode, b.tilt, has_sun ? &sun : nullptr);
        if (d.sun_missing) S.rt_note = "The scene's sun is not known here: the normal is drawn.";
        for (const eg::Polyline& pl : eg::beam_lines(faces[k], d.dir, b.spread, eg::beam_length(b.reach))) draw_world_polyline(dl, v, pl, colour, 1.3f);
    }
    // (the face itself)
    const eg::V a = eg::mul(face.u, face.hu), c = eg::mul(face.v, face.hv);
    const eg::V corner[4] = {eg::add(eg::add(face.centre, a), c), eg::sub(eg::add(face.centre, c), a), eg::sub(eg::sub(face.centre, a), c), eg::sub(eg::add(face.centre, a), c)};
    for (int k = 0; k < 4; k++) draw_world_line(dl, v, corner[k], corner[(k + 1) % 4], colour, 1.8f);
}

/// The helper drawing of the ray tracing values, for the selected light and the selected emissive mark only: a light's source (a sphere or a disc),
/// a rectangle light's beam, an emissive mark's beam from its material's largest face
void draw_rt_helpers(ImDrawList* dl, const View& v, bool has_selected_object, uint64_t selected_object) {
    S.rt_note.clear();
    if (const ell::ResolvedLight* l = selected(); l && l->enabled && l->placed) {
        const eg::V p = v3(l->position), dir = v3(l->direction);
        const ImU32 colour = IM_COL32(120, 255, 255, 255);
        if (l->kind == ell::Kind::kPoint || l->kind == ell::Kind::kSpot) {
            const me::LightKind k = l->kind == ell::Kind::kSpot ? me::LightKind::kSpot : me::LightKind::kPoint;
            for (const eg::Polyline& pl : eg::source_outline(k, p, dir, l->rt.size)) draw_world_polyline(dl, v, pl, colour, 1.5f);
        } else if (l->kind == ell::Kind::kRect) {
            eg::EmitFace f;
            f.centre = p, f.normal = eg::normalized(dir, {0, -1, 0}), f.u = v3(l->axis_u), f.v = v3(l->axis_v), f.hu = l->half_extent[0], f.hv = l->half_extent[1];
            draw_beam(dl, v, f, l->rt.beam, colour);
        }
    }
    if (!S.rt_mark.valid || !has_selected_object || S.rt_mark.object != selected_object || !S.edits) return;
    const auto it = S.objects.by_hash.find(selected_object);
    if (it == S.objects.by_hash.end()) return;
    const ell::ObjectInfo& o = S.objects.info[it->second];
    const me::Emissive* e = S.edits->find_emissive(selected_object, "", S.rt_mark.material);
    if (!e) e = S.edits->find_emissive(0, o.actor, S.rt_mark.material);
    eg::EmitFace face;
    std::string shape;
    bool from_piece = false;
    if (e && !e->piece.empty() && S.sel_have && S.surf.valid && S.surf.object == selected_object && S.surf.material == S.rt_mark.material && S.sel_surf.piece >= 0 && e->piece == S.sel_surf.name) {
        // (the face of the piece itself: its area-weighted centre and normal, its extent along two axes in its plane)
        const eg::V n = eg::normalized(v3(S.sel_surf.normal), {0, 1, 0});
        const eg::V up = std::fabs(n.y) > 0.95f ? eg::V{1, 0, 0} : eg::V{0, 1, 0};
        const eg::V ua = eg::normalized(eg::cross(up, n), {1, 0, 0}), va = eg::cross(n, ua);
        const eg::V c = v3(S.sel_surf.centre);
        float hu = 0.01f, hv = 0.01f;
        for (uint32_t i = 0; i < S.sel_surf.tri_count * 3; i++) {
            const eg::V d = eg::sub(eg::V{S.sel_surf.tris[3 * i], S.sel_surf.tris[3 * i + 1], S.sel_surf.tris[3 * i + 2]}, c);
            hu = std::max(hu, std::fabs(eg::dot(d, ua))), hv = std::max(hv, std::fabs(eg::dot(d, va)));
        }
        face = eg::EmitFace{};
        face.centre = c, face.normal = n, face.u = ua, face.v = va, face.hu = hu, face.hv = hv;
        face.near_square = !S.sel_surf.flat;   // (the one weakness left: a piece that is not nearly flat has no single normal: a bulb, a curved glass)
        from_piece = true;
    }
    if (!from_piece && (!e || !ell::emissive_face(o, S.rt_mark.material, S.rot, &face, &shape))) return;
    draw_beam(dl, v, face, e->beam, IM_COL32(255, 200, 60, 255));
    if (from_piece) { if (face.near_square) S.rt_note = "The piece is not nearly flat (its normals differ by more than about 25 degrees): its normal is an average; use Side to say which way it faces."; }
    else if (face.cube_like) S.rt_note = "A box with three alike sides (a bulb?): the emitting face is a guess; use Side to say which.";
    else if (face.near_square) S.rt_note = "The box's largest face is nearly square: the emitting face is a guess; use Side to say which.";
}

/// What a hovered row of the panel stands for, in the picture: a material's surface (a tint on the shape boxes that use it), a light's marker (ringed)
void draw_row_hovers(ImDrawList* dl, const View& v) {
    if (S.row_hover_object && (!S.row_hover_material.empty() || !S.row_hover_slots.empty())) {
        const auto it = S.objects.by_hash.find(S.row_hover_object);
        if (it != S.objects.by_hash.end()) {
            const ell::ObjectInfo& o = S.objects.info[it->second];
            static std::string key;
            static std::vector<MkwVkSurface> surfs;
            std::string want = std::to_string(S.row_hover_object) + "|" + S.row_hover_material;
            for (int k : S.row_hover_slots) want += "," + std::to_string(k);
            const auto hovered = [&](size_t k) { return S.row_hover_slots.empty() ? o.shape_materials[k] == S.row_hover_material : std::find(S.row_hover_slots.begin(), S.row_hover_slots.end(), (int)k) != S.row_hover_slots.end(); };
            if (want != key) {   // (a mesh per shape of the material, made when the hover changes)
                for (MkwVkSurface& x : surfs) surface_release(&x);
                surfs.clear();
                for (size_t k = 0; k < o.shape_materials.size() && surfs.size() < 24; k++) {
                    MkwVkSurface sf{};
                    if (hovered(k) && shape_visible(o, k) && fetch_surface(o, k, -1, eg::V{0, 0, 0}, &sf) && sf.tri_count) surfs.push_back(sf);
                    else surface_release(&sf);
                }
                key = want;
            }
            for (const MkwVkSurface& sf : surfs) draw_surface(dl, v, sf, IM_COL32(120, 200, 255, 80), IM_COL32(180, 230, 255, 240));
            if (!surfs.empty()) return;
            for (size_t k = 0; k < o.shapes.size() && k < o.shape_materials.size(); k++) {
                if (!hovered(k) || !shape_visible(o, k)) continue;
                const eg::Obb b = eg::model_box_to_world(o.pose, S.rot, o.shapes[k]);
                if (b.half.x > 1e-4f && b.half.y > 1e-4f && b.half.z > 1e-4f) draw_box_tint(dl, v, b, IM_COL32(120, 200, 255, 70), IM_COL32(180, 230, 255, 240));
            }
        }
    }
    if (!S.row_hover_light.empty())
        for (const ell::LightMarker& m : S.markers)
            if (m.index < S.merged.size() && S.merged[m.index].id == S.row_hover_light) dl->AddCircle(ImVec2(m.x, m.y), 13.0f, IM_COL32(255, 255, 255, 255), 24, 2.5f);
}

/// The clicked surface as the chosen scope covers it: this piece, or every shape of this material on the object (the same for "every object of this kind": the others are not in view)
bool draw_selected_surfaces(ImDrawList* dl, const View& v, uint64_t object) {
    if (!S.surf.valid || S.surf.object != object || !S.sel_have) return false;
    if (S.scope == 0) return draw_surface(dl, v, S.sel_surf, IM_COL32(255, 230, 80, 80), IM_COL32(255, 255, 110, 255)), true;
    const auto it = S.objects.by_hash.find(object);
    if (it == S.objects.by_hash.end()) return false;
    const ell::ObjectInfo& o = S.objects.info[it->second];
    std::string key = std::to_string(object) + "|" + S.surf.material + "|" + std::to_string(S.scope) + "|" + std::to_string(S.surf.shape);
    for (int k : S.scope_slots) key += "," + std::to_string(k);
    if (key != S.scope_key) {   // (made once per selection and scope: a mesh per shape of the material)
        for (MkwVkSurface& x : S.scope_surfs) surface_release(&x);
        S.scope_surfs.clear();
        for (size_t k = 0; k < o.shape_materials.size() && S.scope_surfs.size() < 24; k++) {
            MkwVkSurface sf{};
            const bool wanted = S.scope == 3 ? (int)k == S.surf.shape
                              : S.scope == 4 ? std::find(S.scope_slots.begin(), S.scope_slots.end(), (int)k) != S.scope_slots.end()
                                             : o.shape_materials[k] == S.surf.material;
            if (wanted && shape_visible(o, k) && fetch_surface(o, k, -1, eg::V{0, 0, 0}, &sf) && sf.tri_count) S.scope_surfs.push_back(sf);
            else surface_release(&sf);
        }
        S.scope_key = key;
    }
    for (const MkwVkSurface& sf : S.scope_surfs) draw_surface(dl, v, sf, IM_COL32(255, 230, 80, 70), IM_COL32(255, 255, 110, 255));
    return !S.scope_surfs.empty();
}

// ============================ the marks as emitters: one per connected piece ============================

constexpr ImU32 kCastColour = IM_COL32(255, 170, 40, 230);   // the cast-light colour: not the hover's blue nor the selection's yellow

std::vector<ee::Mark> current_marks() {
    std::vector<ee::Mark> out;
    if (!S.edits) return out;
    for (const me::Emissive& e : S.edits->emissive) {
        ee::Mark m;
        m.object = e.object, m.actor = e.actor, m.material = e.material, m.shape = e.shape, m.piece = e.piece, m.enabled = e.enabled, m.strength = e.strength;
        out.push_back(std::move(m));
    }
    return out;
}

std::string marks_signature(const std::vector<ee::Mark>& marks) {
    std::string s;
    for (const ee::Mark& m : marks) s += std::to_string(m.object) + "|" + m.actor + "|" + m.material + "|" + m.shape + "|" + m.piece + "|" + (m.enabled ? "1" : "0") + ";";
    return s;
}

/// Reads the pieces the marks may cover from the mesh reader, a little each frame, then expands the marks (ee::expand). Restarts when a mark or the objects change
void emit_refresh() {
    if (!S.snap || !S.edits || !host || host->version < 42 || !host->editor_surface) return;
    auto& E = S.emit;
    std::vector<ee::Mark> marks = current_marks();
    const std::string sig = marks_signature(marks);
    if (sig != E.sig || S.objects.info.size() != E.objects_seen) {
        E.sig = sig, E.objects_seen = S.objects.info.size(), E.marks = marks;
        E.pieces.clear(), E.todo.clear(), E.todo_at = 0, E.capped = 0, E.done = false, E.cast_shapes.clear(), E.exp = ee::Expansion{};
        E.hover_mark = E.hover_mark < (int)marks.size() ? E.hover_mark : -1;
        for (uint32_t i = 0; i < S.objects.info.size() && E.todo.size() < 600; i++) {
            const ell::ObjectInfo& o = S.objects.info[i];
            for (size_t k = 0; k < o.shapes.size() && k < o.shape_materials.size(); k++)
                for (const ee::Mark& m : marks)
                    if ((m.object ? m.object == S.snap->objects[i].hash : m.actor == o.actor) && m.material == o.shape_materials[k] && (m.shape.empty() || m.shape == o.shape_names[k])) {
                        E.todo.push_back({i, (int)k});
                        break;
                    }
        }
    }
    if (E.done) return;
    const auto began = std::chrono::steady_clock::now();
    while (E.todo_at < E.todo.size() && std::chrono::steady_clock::now() - began < std::chrono::milliseconds(4)) {
        const auto [oi, slot] = E.todo[E.todo_at++];
        const ell::ObjectInfo& o = S.objects.info[oi];
        MkwVkSurface whole{};
        const bool got = fetch_surface(o, (size_t)slot, -1, eg::V{0, 0, 0}, &whole);
        const int count = got ? whole.piece_count : 0;
        surface_release(&whole);
        if (count > 1000) E.capped++;
        for (int p = 0; p < count && p < 1000 && E.pieces.size() < 8000; p++) {   // (all of a shape's pieces: the caps are for drawing, 80 outlines at a time)
            MkwVkSurface sf{};
            if (fetch_surface(o, (size_t)slot, p, eg::V{0, 0, 0}, &sf) && sf.name[0]) {
                PieceRec rec;
                rec.s.object = S.snap->objects[oi].hash, rec.s.actor = o.actor, rec.s.material = o.shape_materials[(size_t)slot], rec.s.shape = o.shape_names[(size_t)slot];
                rec.s.shape_slot = slot, rec.s.piece = sf.name, rec.s.ref = (int)E.pieces.size();
                std::copy(sf.centre, sf.centre + 3, rec.s.centre), std::copy(sf.normal, sf.normal + 3, rec.s.normal), rec.s.area = sf.area;
                if (sf.segs && sf.seg_count) rec.segs.assign(sf.segs, sf.segs + 6 * std::min<uint32_t>(sf.seg_count, 240));
                E.pieces.push_back(std::move(rec));
            }
            surface_release(&sf);
        }
    }
    if (E.todo_at >= E.todo.size()) {
        std::vector<ee::Surface> surfaces;
        for (const PieceRec& r : E.pieces) surfaces.push_back(r.s);
        E.exp = ee::expand(E.marks, surfaces);
        for (const ee::Emitter& e : E.exp.emitters) E.cast_shapes.insert(std::to_string(e.surface.object) + "|" + std::to_string(e.surface.shape_slot));
        E.done = true;
        logf("vk: map editor: marks: %zu marks cover %zu pieces that cast light (%zu excluded, %zu too small to draw%s)", E.marks.size(), E.exp.emitters.size(), E.exp.excluded, E.exp.tiny,
             E.capped ? ", some shapes have over 1000 pieces: the first 1000 are used" : "");
    }
}

bool shape_casts(uint64_t hash, int slot) { return S.emit.cast_shapes.count(std::to_string(hash) + "|" + std::to_string(slot)) != 0; }

/// Every piece that casts light, in the picture: a thin outline in the cast colour and a small emitter sign at its centre; the nearest first, at most 80, within 60 m
void draw_cast_marks(ImDrawList* dl, const View& v) {
    if (!S.show_casters || !v.have_eye || S.emit.exp.emitters.empty()) return;
    struct Near {
        float d;
        size_t i;
    };
    std::vector<Near> order;
    for (size_t i = 0; i < S.emit.exp.emitters.size(); i++) {
        const ee::Emitter& e = S.emit.exp.emitters[i];
        if (!e.draw) continue;
        const float d = editor_logic::distance_between(v.eye, e.surface.centre);
        if (d < 60.0f) order.push_back({d, i});
    }
    std::sort(order.begin(), order.end(), [](const Near& a, const Near& b) { return a.d < b.d; });
    size_t drawn = 0;
    for (const Near& n : order) {
        const ee::Emitter& e = S.emit.exp.emitters[n.i];
        const bool hot = (S.emit.hover_mark >= 0 && e.mark == S.emit.hover_mark) || (S.emit.open_mark >= 0 && e.mark == S.emit.open_mark);   // (a row's hover, or the mark open on the card)
        const me::ProjectResult c = me::project(v.view_proj, me::Vec3{e.surface.centre[0], e.surface.centre[1], e.surface.centre[2]}, v.conv, v.rect);
        if (c.status != me::ProjectStatus::kOk) continue;
        if (drawn++ >= 80) break;
        const ImU32 col = hot ? IM_COL32(255, 235, 140, 255) : kCastColour;
        if (e.surface.ref >= 0 && (size_t)e.surface.ref < S.emit.pieces.size()) {
            const std::vector<float>& sg = S.emit.pieces[(size_t)e.surface.ref].segs;
            for (size_t k = 0; k + 5 < sg.size(); k += 6) {
                editor_surface::P2 a, b;
                if (editor_surface::clip_segment(v.view_proj, sg.data() + k, sg.data() + k + 3, v.rect, v.conv.flip_y, &a, &b)) dl->AddLine(ImVec2(a.x, a.y), ImVec2(b.x, b.y), col, hot ? 2.0f : 1.0f);
            }
        }
        // the emitter sign: a small disc with four ticks at the piece's centre
        const float r = hot ? 6.0f : 4.0f;
        dl->AddCircleFilled(ImVec2(c.x, c.y), r * 0.6f, col);
        for (int t = 0; t < 4; t++) {
            const float ax = (t == 0) - (t == 2), ay = (t == 1) - (t == 3);
            dl->AddLine(ImVec2(c.x + ax * r, c.y + ay * r), ImVec2(c.x + ax * (r + 4.0f), c.y + ay * (r + 4.0f)), col, 1.0f);
        }
    }
}

void draw_markers(const View& v, bool has_selected_object, uint64_t selected_object) {
    if (!S.snap) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    S.boxes_drawn = 0;
    if (v.have_eye) draw_rt_helpers(dl, v, has_selected_object, selected_object);
    emit_refresh();
    draw_cast_marks(dl, v);
    if (v.have_eye) {
        const std::vector<BoxRef> boxes = S.boxes_near ? object_boxes(v, std::min(v.marker_distance, S.box_distance), kMaxBoxes, true) : std::vector<BoxRef>();
        for (const BoxRef& b : boxes) {
            draw_box(dl, v, b.box, IM_COL32(90, 200, 230, 150), 1.0f);
            S.boxes_drawn++;
        }
        if (has_selected_object) {   // (always, however big, and whether or not the camera is inside it)
            const auto it = S.objects.by_hash.find(selected_object);
            if (it != S.objects.by_hash.end() && draw_selected_surfaces(dl, v, selected_object)) {
                S.boxes_drawn++;   // (the chosen scope's triangles were drawn: no box)
            } else if (it != S.objects.by_hash.end() && S.objects.info[it->second].has_bound) {
                const ell::ObjectInfo& o = S.objects.info[it->second];
                // (the shape box that holds the clicked point, bright; the object's others thin and faint, and a long one (a room's shell, a floor) not at all)
                const std::vector<eg::Obb> mine = world_boxes_of(o);
                size_t bright = mine.size();
                if (S.pick_has) {
                    const eg::PointPick hit = eg::pick_by_point(mine, v3(S.pick_point), kPointSlack, kPointTolerance);
                    if (hit.found) bright = hit.index;
                }
                for (size_t k = 0; k < mine.size(); k++) {
                    if (k == bright) {
                        if (eg::longest_side(mine[k]) > kTintMaxSide) draw_surface_mark(dl, v, v3(S.pick_point), IM_COL32(255, 255, 90, 255));
                        else draw_box_tint(dl, v, mine[k], IM_COL32(255, 230, 80, 55), IM_COL32(255, 255, 90, 255));
                        S.boxes_drawn++;
                    }
                    else if (eg::longest_side(mine[k]) <= S.box_max_side) draw_box(dl, v, mine[k], IM_COL32(255, 255, 90, 70), 0.8f), S.boxes_drawn++;
                }
            }
        }
        draw_row_hovers(dl, v);
        draw_hover(dl, v);
    }
    draw_light_markers(dl, v);
    draw_handle(dl, v);
}

void draw_lights_tab(float u) {
    if (!S.snap) return void(ImGui::TextDisabled("no map yet"));
    draw_lights_tab_body(u);
}
void draw_scene_tab() { draw_scene_tab_body(); }
void draw_object_tab(float u, bool has_selected_object, uint64_t selected_object) {
    if (S.snap) draw_object_tab_body(u, has_selected_object, selected_object);
}

int take_tab_request() {
    const int t = S.tab_request;
    S.tab_request = -1;
    return t;
}

bool take_light_selected() {
    const bool was = S.light_selected;
    S.light_selected = false;
    return was;
}

void toggle_windows() { S.windows_hidden = !S.windows_hidden, logf("vk: map editor: the panel is %s", S.windows_hidden ? "hidden" : "shown"); }

/// Every choice of what the files do not say, and how the boxes are drawn, in one place
void draw_calibration() {
    ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.5f, 1.0f), "What the files do not say");
    ImGui::TextWrapped("Rotation order of a placement's Rotate (which one hugs the objects' boxes to the scenery):");
    int order = (int)S.rot.order;
    static const char* const names[eg::kRotOrders] = {"XYZ: Rx * Ry * Rz", "XZY: Rx * Rz * Ry", "YXZ: Ry * Rx * Rz", "YZX: Ry * Rz * Rx", "ZXY: Rz * Rx * Ry", "ZYX: Rz * Ry * Rx"};
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##rotorder", &order, names, eg::kRotOrders)) S.rot.order = (eg::RotOrder)order;
    ImGui::Checkbox("Negate the angles (the other handedness)", &S.rot.negate);
    ImGui::Spacing();
    ImGui::TextWrapped("A baked rectangle's two lengths are half sizes or whole ones, and its normal faces one way or the other. Change these until the outlines frame the windows.");
    if (ImGui::RadioButton("Half sizes: the corners at +-extent", !S.rect.whole_extent)) S.rect.whole_extent = false;
    if (ImGui::RadioButton("Whole sizes: the corners at +-extent / 2", S.rect.whole_extent)) S.rect.whole_extent = true;
    ImGui::Checkbox("The normal is -(u x v), not u x v", &S.rect.flip_normal);
    ImGui::Separator();
    ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.5f, 1.0f), "Boxes");
    ImGui::Checkbox("Draw the boxes of the objects near the camera", &S.boxes_near);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::SliderFloat("##boxdist", &S.box_distance, 2.0f, 200.0f, "boxes within %.0f m", ImGuiSliderFlags_Logarithmic);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::SliderFloat("##boxside", &S.box_max_side, 1.0f, 200.0f, "not longer than %.0f m", ImGuiSliderFlags_Logarithmic);
    ImGui::TextWrapped("(The selected object's box is always drawn. Boxes the camera is inside are skipped, here and in picking.)");
}

void end_frame() {
    S.windows.clear();
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g) return;
    for (ImGuiWindow* w : g->Windows) {
        if (!w->Active || w->Hidden || (w->Flags & ImGuiWindowFlags_ChildWindow) || (w->Flags & ImGuiWindowFlags_Tooltip)) continue;
        S.windows.push_back({w->Pos.x, w->Pos.y, w->Pos.x + w->Size.x, w->Pos.y + (w->Collapsed ? w->TitleBarHeight : w->Size.y)});
    }
}

bool covered(float x, float y) { return ell::covered(S.windows, x, y); }
bool windows_visible() { return !S.windows_hidden; }

Click click(float x, float y, const View& v) {
    Click out;
    S.last_click_x = x, S.last_click_y = y;
    if (!S.snap) return out;
    const int i = ell::pick_light_marker(S.markers, x, y, editor_logic::click_radius(v.picture_h));
    if (i >= 0) {
        select_light(S.merged[S.markers[(size_t)i].index]);
        return out.light = true, out;
    }
    S.has_sel = false;
    S.ray_actor.clear();
    eg::V o, d;
    if (!v.have_eye || !ray_at(v, x, y, &o, &d)) return out;
    // the boxes the ray enters from outside (the camera's own are ignored), nearest first, the smaller of equals first; the same place again
    // steps to the next one behind
    const std::vector<BoxRef> boxes = object_boxes(v, v.marker_distance, 4000);
    std::vector<eg::Obb> obbs;
    for (const BoxRef& b : boxes) obbs.push_back(b.box);
    const std::vector<eg::BoxHit> hits = eg::pick_boxes(o, d, obbs, std::max(v.marker_distance * 2.0f, 50.0f));
    std::vector<uint64_t> ids;
    std::vector<size_t> first;   // (an object with several boxes in the ray counts once, at its nearest)
    for (size_t n = 0; n < hits.size(); n++) {
        const uint64_t h = S.snap->objects[boxes[hits[n].index].object].hash;
        if (std::find(ids.begin(), ids.end(), h) != ids.end()) continue;
        ids.push_back(h), first.push_back(n);
    }
    if (ids.empty()) return S.cycle.has = false, out;   // (nothing under the pixel: no approximate point either)
    const size_t k = eg::cycle_choice(ids, &S.cycle, x, y);
    out.object = true, out.hash = ids[k];
    {   // (the clicked point as far as the boxes say it: approximate; the depth pick, when it is on, replaces it)
        const eg::V hit = eg::add(o, eg::mul(d, hits[first[k]].t));
        const float approx[3] = {hit.x, hit.y, hit.z};
        S.pick_has = true, S.pick_exact = false, std::copy(approx, approx + 3, S.pick_point);
        if (S.move_next_click && S.has_sel) {
            S.move_next_click = false;
            if (move_selected_to(approx, "approximate: the ray's hit on a box")) S.refine_pending = editor_depth::switch_on(), S.refine_source = S.sel_source, S.refine_id = S.sel_id;
        }
    }
    S.ray_actor = S.snap->objects[boxes[hits[first[k]].index].object].actor;
    logf("vk: map editor: click at (%.0f, %.0f): %zu boxes in the ray, took number %zu (%s): %s", (double)x, (double)y, ids.size(), k + 1, k == 0 ? "the nearest" : "behind it",
         S.ray_actor.c_str());
    return out;
}

// ============================ the scripted verbs ============================

namespace {

void say(const char* fmt, const std::string& a) { logf(fmt, a.c_str()); }

/// The pixel of the centre of the nearest box of an actor that is in the picture (last frame's view)
bool pixel_of_actor(const std::string& actor, float* x, float* y) {
    const View& v = S.view;
    if (!S.snap || !v.have_eye) return false;
    float best = FLT_MAX;
    bool found = false;
    for (const ell::ObjectInfo& o : S.objects.info) {
        if (!o.has_bound || o.actor != actor) continue;
        const me::ProjectResult r = me::project(v.view_proj, main_centre(o), v.conv, v.rect);
        const float d = editor_logic::distance_between(v.eye, o.pose.position);
        if (r.status == me::ProjectStatus::kOk && d < best) best = d, *x = r.x, *y = r.y, found = true;
    }
    return found;
}

me::LightKind kind_from_word(const std::string& w, bool* ok) {
    *ok = true;
    if (w == "spot") return me::LightKind::kSpot;
    if (w == "rectangle") return me::LightKind::kRectangle;
    if (w == "point") return me::LightKind::kPoint;
    return *ok = false, me::LightKind::kPoint;
}

}  // namespace

void note_surface(uint64_t object, int shape, const float point[3]) {
    S.surf_stamp++;
    S.emit.open_mark = -1, S.cast_open = false;   // (another surface: no mark is being edited, the steps close)
    S.surf = decltype(S.surf){};
    surface_release(&S.sel_surf), S.sel_have = false, S.scope = 0, S.scope_key.clear();
    const auto it = S.objects.by_hash.find(object);
    if (it == S.objects.by_hash.end() || shape < 0) return;
    const ell::ObjectInfo& o = S.objects.info[it->second];
    if ((size_t)shape >= o.shape_materials.size()) return;
    S.surf = {true, object, shape, o.shape_materials[(size_t)shape]};
    const eg::V at = point ? v3(point) : eg::V{0, 0, 0};
    S.sel_have = fetch_surface(o, (size_t)shape, point ? -2 : -1, at, &S.sel_surf) && S.sel_surf.tri_count > 0;   // (the piece clicked, or the whole shape from a row)
}

void clear_surface() { S.surf = decltype(S.surf){}; }
void deselect_light() { S.has_sel = false; }
void clear_selection() { S.has_sel = false, S.surf = decltype(S.surf){}; }


// ============================ the filters, the tree, the walk through the glowing surfaces ============================

namespace {

/// How many objects and surfaces the filters hide: made again when a switch or the snapshot changes
void refresh_filter_counts() {
    if (!S.filters_stale) return;
    S.filters_stale = false;
    S.hidden_objects = S.hidden_surfaces = 0, S.total_objects = (uint32_t)S.objects.info.size();
    for (const ell::ObjectInfo& o : S.objects.info) {
        if (!object_visible(o)) S.hidden_objects++;
        for (size_t k = 0; k < o.shapes.size(); k++) S.hidden_surfaces += !shape_visible(o, k);
    }
}

bool contains_nocase(const std::string& hay, const char* needle) {
    if (!needle[0]) return true;
    const size_t n = std::strlen(needle);
    for (size_t i = 0; i + n <= hay.size(); i++) {
        size_t k = 0;
        while (k < n && std::tolower((unsigned char)hay[i + k]) == std::tolower((unsigned char)needle[k])) k++;
        if (k == n) return true;
    }
    return false;
}

std::string shortened(const std::string& s, size_t n) { return s.size() <= n ? s : s.substr(0, n - 3) + "..."; }

/// One node of the tree: the sub-object's name (or "part n") and its shapes
struct TreeNode {
    std::string name;
    bool generic = false;
    std::vector<int> slots;
};

/// The object's visible shapes grouped by the sub-object their names say, in byte order of the node's name (the host's grouping: host/oot_model_mesh.h)
std::vector<TreeNode> tree_nodes(const ell::ObjectInfo& o, const char* filter) {
    std::vector<TreeNode> out;
    for (size_t k = 0; k < o.shapes.size(); k++) {
        if (!shape_visible(o, k)) continue;
        const std::string mat = k < o.shape_materials.size() ? o.shape_materials[k] : std::string();
        if (!contains_nocase(o.shape_names[k], filter) && !contains_nocase(mat, filter)) continue;
        const std::string node = k < o.shape_nodes.size() ? o.shape_nodes[k] : std::string();
        auto it = std::find_if(out.begin(), out.end(), [&](const TreeNode& n) { return n.name == node; });
        if (it == out.end()) out.push_back(TreeNode{node, k < o.shape_generic.size() && o.shape_generic[k], {}}), it = out.end() - 1;
        it->slots.push_back((int)k);
    }
    std::sort(out.begin(), out.end(), [](const TreeNode& a, const TreeNode& b) { return a.name < b.name; });
    int part = 0;
    for (TreeNode& n : out)
        if (n.generic) n.name = "part " + std::to_string(++part);
    return out;
}

void tree_select(uint64_t hash, int slot, int scope, const TreeNode* node) {
    note_surface(hash, slot, nullptr);
    S.scope = scope, S.scope_key.clear();
    S.scope_slots.clear(), S.scope_node.clear();
    if (node) S.scope_slots = node->slots, S.scope_node = node->name;
    S.frame_req = FrameRequest{FrameRequest::kSurface, hash, "", slot};
}

void tree_hover(uint64_t hash, const std::vector<int>& slots) {
    if (ImGui::IsItemHovered()) S.row_hover_object = hash, S.row_hover_material.clear(), S.row_hover_slots = slots;
}

void cast_dot(bool on);

/// The clicked piece's row: a bar at its left edge, and the tree scrolled to it the once a new click opens it
void selected_mark(bool on, bool scroll) {
    if (!on) return;
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(mn.x - 4.0f, mn.y), ImVec2(mn.x - 1.0f, mx.y), IM_COL32(255, 230, 80, 255));
    if (scroll) ImGui::SetScrollHereY(0.5f);
}

/// The selected object as a tree: sub-object, material, shape (the piece clicked is told under its shape). A row's hover tints its surfaces in the picture, a click makes it the scope
void draw_surface_tree(const ell::ObjectInfo& o, uint64_t hash) {
    if (o.shapes.empty()) return;
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##treefilter", "Find", S.tree_filter, sizeof S.tree_filter);
    const std::vector<TreeNode> nodes = tree_nodes(o, S.tree_filter);
    if (nodes.empty()) return;
    const bool selected_here = S.surf.valid && S.surf.object == hash;
    const bool fresh = ImGui::GetStateStorage()->GetInt(ImGui::GetID("##treestamp")) != (int)S.surf_stamp;   // a new click: its path opens once
    if (fresh) ImGui::GetStateStorage()->SetInt(ImGui::GetID("##treestamp"), (int)S.surf_stamp);
    const bool one_node = nodes.size() == 1;   // (a single group: no node level)
    for (size_t ni = 0; ni < nodes.size(); ni++) {
        const TreeNode& n = nodes[ni];
        bool holds_selected = false;
        for (int slot : n.slots) holds_selected |= selected_here && S.surf.shape == slot;
        ImGui::PushID((int)ni);
        bool open = true;
        if (!one_node) {
            if (n.slots.size() == 1) {   // (a one-shape node: the shape itself)
                const int slot = n.slots[0];
                const std::string mat = (size_t)slot < o.shape_materials.size() ? o.shape_materials[(size_t)slot] : std::string();
                ImGui::TreeNodeEx(("##leaf" + std::to_string(slot)).c_str(), ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth | (selected_here && S.surf.shape == slot ? ImGuiTreeNodeFlags_Selected : 0), "%s  [%s]", shortened(n.name.empty() ? o.shape_names[(size_t)slot] : n.name, 34).c_str(), mat.c_str());
                tree_hover(hash, n.slots);
                cast_dot(shape_casts(hash, slot));
                selected_mark(selected_here && S.surf.shape == slot, fresh);
                if (ImGui::IsItemClicked()) tree_select(hash, slot, 3, nullptr);
                ImGui::PopID();
                continue;
            }
            if (holds_selected && fresh) ImGui::SetNextItemOpen(true);
            char head[200];
            std::snprintf(head, sizeof head, "%s (%zu shapes)", n.name.empty() ? "(no sub-object)" : shortened(n.name, 40).c_str(), n.slots.size());
            open = ImGui::TreeNodeEx(head, ImGuiTreeNodeFlags_SpanAvailWidth | (S.scope == 4 && S.scope_node == n.name ? ImGuiTreeNodeFlags_Selected : 0));
            tree_hover(hash, n.slots);
            {
                bool any = false;
                for (int slot : n.slots) any |= shape_casts(hash, slot);
                cast_dot(any);
            }
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) tree_select(hash, n.slots[0], 4, &n);
        }
        if (open) {
            // the materials of the node, each with its shapes
            std::vector<std::string> mats;
            for (int slot : n.slots) {
                const std::string m = (size_t)slot < o.shape_materials.size() ? o.shape_materials[(size_t)slot] : std::string();
                if (std::find(mats.begin(), mats.end(), m) == mats.end()) mats.push_back(m);
            }
            for (const std::string& m : mats) {
                std::vector<int> of;
                for (int slot : n.slots)
                    if ((size_t)slot < o.shape_materials.size() && o.shape_materials[(size_t)slot] == m) of.push_back(slot);
                bool holds = false;
                for (int slot : of) holds |= selected_here && S.surf.shape == slot;
                ImGui::PushID(m.c_str());
                if (holds && fresh) ImGui::SetNextItemOpen(true);
                char head[240];
                std::snprintf(head, sizeof head, "%s (%zu)", m.empty() ? "(no material named)" : shortened(m, 44).c_str(), of.size());
                const bool mopen = ImGui::TreeNodeEx(head, ImGuiTreeNodeFlags_SpanAvailWidth | (selected_here && S.scope == 1 && S.surf.material == m ? ImGuiTreeNodeFlags_Selected : 0));
                {
                    bool any = false;
                    for (int slot : of) any |= shape_casts(hash, slot);
                    cast_dot(any);
                }
                if (ImGui::IsItemHovered()) S.row_hover_object = hash, S.row_hover_material = m, S.row_hover_slots.clear();
                if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) tree_select(hash, of[0], 1, nullptr);
                if (mopen) {
                    for (int slot : of) {
                        ImGui::PushID(slot);
                        const bool here = selected_here && S.surf.shape == slot;
                        ImGui::TreeNodeEx("##shape", ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth | (here && S.scope == 3 ? ImGuiTreeNodeFlags_Selected : 0), "%s", shortened(o.shape_names[(size_t)slot], 52).c_str());
                        tree_hover(hash, {slot});
                        cast_dot(shape_casts(hash, slot));
                        selected_mark(here, fresh);
                        if (ImGui::IsItemHovered() && o.shape_names[(size_t)slot].size() > 52) ImGui::SetTooltip("%s", o.shape_names[(size_t)slot].c_str());
                        if (ImGui::IsItemClicked()) tree_select(hash, slot, 3, nullptr);
                        if (here && S.sel_have && S.sel_surf.piece_count > 1) {   // (the piece clicked, under its shape)
                            ImGui::Indent();
                            if (ImGui::Selectable(("piece " + std::to_string(S.sel_surf.piece + 1) + " of " + std::to_string(S.sel_surf.piece_count)).c_str(), S.scope == 0)) S.scope = 0, S.scope_key.clear();
                            ImGui::Unindent();
                        }
                        ImGui::PopID();
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (!one_node) ImGui::TreePop();
        }
        ImGui::PopID();
    }
}

/// A coloured dot at the end of a tree row whose surface casts light (the cast colour of the picture)
void cast_dot(bool on) {
    if (!on) return;
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(mx.x - 10.0f, (mn.y + mx.y) * 0.5f), 4.0f, kCastColour);
}

/// A click on a mark's row: the nearest piece it covers is selected, the camera flies there, and the mark's card opens
void mark_select(int i) {
    const auto& E = S.emit;
    if (i < 0 || (size_t)i >= E.marks.size()) return;
    const ee::Mark& m = E.marks[(size_t)i];
    const ee::Emitter* best = nullptr;
    float best_d = FLT_MAX;
    for (const ee::Emitter& e : E.exp.emitters) {
        if (e.mark != i) continue;
        const float d = S.view.have_eye ? editor_logic::distance_between(S.view.eye, e.surface.centre) : 0.0f;
        if (d < best_d) best_d = d, best = &e;
    }
    if (!best) return;
    note_surface(best->surface.object, best->surface.shape_slot, best->surface.centre);
    S.scope = m.piece.empty() ? (m.shape.empty() ? (m.object ? 1 : 2) : 3) : 0, S.scope_key.clear();
    S.frame_req = FrameRequest{FrameRequest::kSurface, best->surface.object, "", best->surface.shape_slot};
    S.glow_hash = best->surface.object;
    S.emit.open_mark = i;
}

/// The Lights tab's list of marks: "Surfaces that cast light (N marks, M surfaces)", one row per mark
void draw_mark_rows() {
    if (!S.edits || S.edits->emissive.empty()) return;   // (no mark: no header)
    const auto& E = S.emit;
    const size_t n = S.edits->emissive.size();
    char head[120];
    std::snprintf(head, sizeof head, "Cast light (%zu)###castlist", n);
    ImGui::PushStyleColor(ImGuiCol_Text, kCastColour);
    const bool open = ImGui::CollapsingHeader(head, n ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    ImGui::PopStyleColor();
    if (!open) return;
    int remove = -1;
    const std::vector<ee::Mark> marks = current_marks();
    for (size_t i = 0; i < marks.size(); i++) {
        const ee::Mark& m = marks[i];
        const ell::ObjectInfo* obj = m.object ? S.objects.find(m.object) : nullptr;
        char label[300];
        const std::string who = obj ? obj->actor : (m.actor + " (all)");
        const size_t covered = i < E.exp.pieces_of.size() ? E.exp.pieces_of[i] : (size_t)0;
        const int sc = ee::scope_of(m);
        std::snprintf(label, sizeof label, "%s (%zu) %s, %s%s##mark%zu", sc == ee::kPiece ? "piece" : sc == ee::kShape ? "shape" : sc == ee::kMaterial ? "material" : "kind", covered, shortened(who, 14).c_str(), shortened(m.material, 14).c_str(), m.enabled ? "" : " [off]", i);
        const std::string nl(1, (char)10);
        const std::string full = ee::scope_words(m) + nl + who + nl + m.material + (m.shape.empty() ? std::string() : nl + "shape " + m.shape) + (m.piece.empty() ? std::string() : nl + "piece " + m.piece) + nl + "strength " + std::to_string(m.strength).substr(0, 5) + ", " + std::to_string(covered) + " pieces" + (m.enabled ? "" : ", excluded (does not cast light)");
        ImGui::PushID((int)i);
        const bool picked = ImGui::Selectable(label, E.open_mark == (int)i, 0, ImVec2(ImGui::GetContentRegionAvail().x - 28.0f, 0));
        if (ImGui::IsItemHovered()) S.emit.hover_mark = (int)i;   // (all its pieces are outlined brighter in the picture)
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", full.c_str());
        if (picked) mark_select((int)i);   // (the nearest piece it covers selected, the camera flies there, its card opens)
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = (int)i;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Delete this mark (it covers %zu surfaces)", i < E.exp.pieces_of.size() ? E.exp.pieces_of[i] : (size_t)0);
        ImGui::PopID();
    }
    if (remove >= 0 && (size_t)remove < S.edits->emissive.size()) {
        const std::string what = ee::scope_words(marks[(size_t)remove]) + " " + marks[(size_t)remove].material;
        S.edits->emissive.erase(S.edits->emissive.begin() + remove);
        S.emit.open_mark = -1;
        edited("emissive removed from the list: " + what, "marks");
    }
}

/// Glowing surfaces (a material that carries the model's emission facts), the objects that have one, nearest the camera first, as many as the filters leave
std::vector<std::pair<uint32_t, int>> glowing_surfaces() {
    std::vector<std::pair<uint32_t, int>> out;
    std::vector<float> dist;
    for (uint32_t i = 0; i < S.objects.info.size(); i++) {
        const ell::ObjectInfo& o = S.objects.info[i];
        if (!ef::object_class_shown(S.filters, o.object_class) || (o.object_class != ef::kScenery && o.object_class != ef::kProp)) continue;   // (scenery and props: a person's or an animal's glowing eyes are not what one looks for)
        for (size_t k = 0; k < o.shapes.size(); k++) {
            if (!(k < o.shape_emissive.size() && o.shape_emissive[k])) continue;
            const int cls = k < o.shape_class.size() ? o.shape_class[k] : 7;
            if (!S.filters.material[cls < ef::kMatCount ? cls : 7]) continue;
            out.push_back({i, (int)k}), dist.push_back(S.view.have_eye ? editor_logic::distance_between(S.view.eye, o.pose.position) : 0.0f);
            break;   // (the first glowing surface of an object: the walk goes object by object)
        }
    }
    std::vector<size_t> order(out.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return dist[a] < dist[b] || (dist[a] == dist[b] && out[a] < out[b]); });
    std::vector<std::pair<uint32_t, int>> sorted;
    for (size_t i : order) sorted.push_back(out[i]);
    return sorted;
}

}  // namespace

bool glow_step(int direction, uint64_t* hash) {
    const std::vector<std::pair<uint32_t, int>> list = glowing_surfaces();
    if (list.empty()) return false;
    int at = S.glow_at;
    if (at < 0 || at >= (int)list.size()) at = direction > 0 ? -1 : (int)list.size();   // (the first press starts at the nearest, or the farthest going back)
    at = (at + direction + (int)list.size()) % (int)list.size();
    S.glow_at = at;
    const ell::ObjectInfo& o = S.objects.info[list[(size_t)at].first];
    *hash = S.snap->objects[list[(size_t)at].first].hash;
    tree_select(*hash, list[(size_t)at].second, 3, nullptr);
    S.surf.valid = true;
    logf("vk: map editor: glowing surface %d of %zu: %s / %s", at + 1, list.size(), o.actor.c_str(), (size_t)list[(size_t)at].second < o.shape_materials.size() ? o.shape_materials[(size_t)list[(size_t)at].second].c_str() : "?");
    return true;
}

/// The filter group of the Advanced tab: the switches, the count of what they hide, and the one line of what the data cannot tell
void draw_filters() {
    bool changed = false;
    static const char* const mat_names[ef::kMatCount] = {"Shadow-only", "Capture-only", "Terrain, foliage", "Water", "Decals", "Translucent", "Cut-out", "Solid"};
    for (int i = ef::kMatCount - 1; i >= 0; i--) changed |= ImGui::Checkbox(mat_names[i], &S.filters.material[i]);
    ImGui::Separator();
    static const char* const kind_names[4] = {"Scenery", "Enemies", "Characters", "Objects"};
    for (int i = 0; i < 4; i++) changed |= ImGui::Checkbox(kind_names[i], &S.filters.kind[i]);
    changed |= ImGui::Checkbox("No model", &S.filters.without_model);
    ImGui::Separator();
    changed |= ImGui::Checkbox("Only glowing", &S.filters.only_emissive);
    if (changed) S.filters_stale = true, S.glow_at = -1;
    if (ImGui::Button("Show all")) S.filters = ef::Filters{}, S.filters.material[0] = S.filters.material[1] = true, S.filters_stale = true;
    ImGui::SameLine();
    if (ImGui::Button("Defaults")) S.filters = ef::Filters{}, S.filters_stale = true;
    refresh_filter_counts();
    if (S.hidden_objects || S.hidden_surfaces) ImGui::TextDisabled("%u objects, %u surfaces hidden", S.hidden_objects, S.hidden_surfaces);
}

void draw_glow_buttons(uint64_t* hash) {
    *hash = 0;
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (ImGui::Button("Previous glowing surface", ImVec2(width, 0))) glow_step(-1, hash);
    ImGui::SameLine();
    if (ImGui::Button("Next glowing surface", ImVec2(width, 0))) glow_step(1, hash);
}

std::string filter_summary() {
    refresh_filter_counts();
    if (!S.hidden_objects && !S.hidden_surfaces) return std::string();
    return std::to_string(S.hidden_objects) + " objects and " + std::to_string(S.hidden_surfaces) + " surfaces are hidden by the filters (Advanced tab)";
}

bool object_index_shown(uint32_t index) { return index >= S.objects.info.size() || object_visible(S.objects.info[index]); }

/// "View": what the game's own data shows in the picture, off by default, remembered for the session
void draw_view_switches() {
    ImGui::Checkbox("Cast-light outlines", &S.show_casters);
    ImGui::Checkbox("Object boxes", &S.boxes_near);
    static const char* const names[ell::kSources] = {"Placed lights", "Object lights", "Baked points", "Baked spots", "Baked rectangles", "Your lights"};
    for (int i = 0; i < ell::kSources - 1; i++) ImGui::Checkbox(names[i], &S.kinds_on[i]);
}

/// What each scope covers for the clicked piece, counted from the mesh reader once for each click (a few fetches: the shape's pieces, the material's shapes)
const ect::ScopeLabels& scope_labels_for(const ell::ObjectInfo& o, uint64_t hash) {
    static std::string key;
    static ect::ScopeLabels labels;
    const std::string want = std::to_string(hash) + "|" + std::to_string(S.surf.shape) + "|" + std::to_string(S.surf_stamp) + "|" + (S.sel_have ? "1" : "0");
    if (want == key) return labels;
    key = want;
    ect::ScopeCounts c;
    const size_t slot = S.surf.shape >= 0 ? (size_t)S.surf.shape : (size_t)-1;
    c.piece_area = S.sel_have && S.sel_surf.piece >= 0 ? S.sel_surf.area : -1.0f;   // (-1: no piece picked, the whole shape is selected)
    if (slot < o.shapes.size()) {
        MkwVkSurface whole{};
        if (fetch_surface(o, slot, -1, eg::V{0, 0, 0}, &whole)) {
            c.shape_pieces = whole.piece_count > 0 ? whole.piece_count : 1;
            for (int p = 0; p < c.shape_pieces && p < 400; p++) {
                MkwVkSurface sf{};
                if (fetch_surface(o, slot, p, eg::V{0, 0, 0}, &sf)) c.shape_area += sf.area;
                surface_release(&sf);
            }
        }
        surface_release(&whole);
        size_t shapes_seen = 0;
        for (size_t k = 0; k < o.shapes.size() && k < o.shape_materials.size() && shapes_seen < 24; k++) {
            if (o.shape_materials[k] != S.surf.material) continue;
            shapes_seen++;
            MkwVkSurface sh{};
            if (fetch_surface(o, k, -1, eg::V{0, 0, 0}, &sh)) c.material_pieces += sh.piece_count > 0 ? sh.piece_count : 1;
            surface_release(&sh);
        }
        c.material_shapes = (int)shapes_seen;
        for (const ell::ObjectInfo& other : S.objects.info) {
            if (other.actor != o.actor) continue;
            if (std::find(other.shape_materials.begin(), other.shape_materials.end(), S.surf.material) != other.shape_materials.end()) c.kind_objects++;
        }
        c.kind_pieces = c.material_pieces * std::max(1, c.kind_objects);
    }
    labels = ect::scope_labels(c);
    return labels;
}

/// The card of the selection, in the order a person reads it: Selected, the actions, (after Cast light) How much and Light, the surfaces folded, the footer. What cannot apply is not drawn
void draw_card(float u, uint64_t hash) {
    const auto it = S.objects.by_hash.find(hash);
    if (it == S.objects.by_hash.end() || !S.snap) return;
    const ell::ObjectInfo& o = S.objects.info[it->second];
    const bool surface = S.surf.valid && S.surf.object == hash;
    const std::vector<ee::Mark> marks = current_marks();
    const size_t slot = surface && S.surf.shape >= 0 ? (size_t)S.surf.shape : (size_t)-1;
    ee::Surface cur;
    int winner = -1;
    if (surface && S.edits) {
        cur.object = hash, cur.actor = o.actor, cur.material = S.surf.material;
        cur.shape = slot < o.shape_names.size() ? o.shape_names[slot] : std::string();
        cur.piece = S.sel_have && S.sel_surf.piece >= 0 && S.sel_surf.piece_count > 1 ? std::string(S.sel_surf.name) : std::string();
        winner = ee::winning_mark(marks, cur);
    }
    const auto covers_of = [&](int mark) { return S.emit.done && mark >= 0 && (size_t)mark < S.emit.exp.pieces_of.size() ? S.emit.exp.pieces_of[(size_t)mark] : (size_t)0; };
    // ---- the layout's inputs, and its answer ----
    const ect::ScopeLabels* counts = surface ? &scope_labels_for(o, hash) : nullptr;
    refresh_filter_counts();
    elay::Input in;
    in.has_object = true, in.has_surface = surface, in.pick_has = S.pick_has, in.can_edit = S.edits != nullptr;
    in.object_name = o.actor, in.material = S.surf.material;
    in.piece_picked = surface && S.sel_have && S.sel_surf.piece >= 0 && S.sel_surf.piece_count > 1;
    in.piece = S.sel_surf.piece, in.piece_count = S.sel_surf.piece_count;
    in.piece_area = in.piece_picked ? S.sel_surf.area : 0.0f, in.shape_area = counts ? counts->counts.shape_area : 0.0f;
    if (surface && slot < o.shape_class.size()) {
        static const char* const words[ef::kMatCount] = {"shadow-only", "capture-only", "terrain or foliage", "water", "decal", "translucent", "cut-out", "opaque"};
        const int cls = o.shape_class[slot];
        if (cls >= 0 && cls < ef::kMatCount) in.material_class = words[cls];
    }
    in.covering = winner;
    in.covering_enabled = winner < 0 || marks[(size_t)winner].enabled;
    in.covering_count = covers_of(winner);
    in.covering_is_piece = winner >= 0 && ee::scope_of(marks[(size_t)winner]) == ee::kPiece;
    in.casting_open = S.cast_open || S.cast_pending;
    for (size_t k = 0; k < o.shapes.size(); k++) in.tree_count += shape_visible(o, k) ? 1 : 0;
    in.hidden_surfaces = (int)S.hidden_surfaces;
    const elay::Layout L = elay::layout_for(in);

    // ---- Selected ----
    ImGui::SeparatorText("Selected");
    ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.55f, 1.0f), "%s", L.object.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", o.actor.c_str());
    if (surface) {
        ImGui::TextColored(ImVec4(0.6f, 0.9f, 1.0f, 1.0f), "%s", shortened(L.surface, 44).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", S.surf.material.c_str());
        ImGui::TextDisabled("%s", L.piece_line.c_str());
        if (!L.material_class.empty()) ImGui::TextDisabled("%s", L.material_class.c_str());
        if (!S.sel_have) warn_line("outline only");
        if (S.sel_have && S.sel_surf.area >= 60.0f) warn_line("whole wall or floor");
    }

    // ---- the actions ----
    if (L.show_actions) {
        ImGui::Spacing();
        ImGui::SeparatorText("Action");
        if (primary_button(L.add_light, 34.0f * u)) add_light_at_pick(false, me::LightKind::kPoint);
        if (L.attach.shown && small_button(L.attach)) add_light_at_pick(true, me::LightKind::kPoint);
        ImGui::Spacing();
        if (!L.state_word.empty()) ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "%s (%zu)", L.state_word.c_str(), covers_of(winner));
        if (primary_button(L.cast, 34.0f * u)) {
            S.cast_open = true;
            S.emit.open_mark = winner >= 0 ? winner : -1;
        }
    }

    // ---- How much, and Light (after Cast light, or while a mark is edited) ----
    const bool apply_now = S.cast_pending && surface && S.edits && winner < 0;
    if (S.cast_pending) S.cast_open = true;
    S.cast_pending = false;
    if (L.show_scope && (S.cast_open || apply_now)) {
        ImGui::Spacing();
        ImGui::SeparatorText("How much");
        const ect::ScopeLabels& lab = *counts;
        elay::ScopeCounts ec;
        ec.piece_area = in.piece_area, ec.shape_area = lab.counts.shape_area, ec.shape_pieces = lab.counts.shape_pieces, ec.material_pieces = lab.counts.material_pieces, ec.material_shapes = lab.counts.material_shapes, ec.kind_objects = lab.counts.kind_objects;
        const elay::ScopeList sl = elay::scope_list(ec, in.piece_picked);
        const auto warn_of = [&](int scope) { return (scope == 1 && lab.warn_material) || (scope == 2 && lab.warn_kind); };
        if (winner >= 0) {   // (an existing mark keeps its scope: that entry only, as text)
            const int ms = ee::scope_of(marks[(size_t)winner]);
            S.scope = ms == ee::kPiece ? 0 : ms == ee::kShape ? 3 : ms == ee::kMaterial ? 1 : 2;
            for (const elay::ScopeEntry& e : sl.entries)
                if (e.scope == S.scope) ImGui::TextColored(warn_of(e.scope) ? ImVec4(1.0f, 0.65f, 0.25f, 1.0f) : ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "%s", e.label.c_str());
        } else {
            bool current_shown = false;
            for (const elay::ScopeEntry& e : sl.entries) current_shown |= e.scope == S.scope;
            if (!current_shown) S.scope = sl.entries.front().scope, S.scope_key.clear();   // (the narrowest, the selection itself, is the default)
            if (sl.plain) {   // (one entry: plain text, not a list)
                ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "%s", sl.entries.front().label.c_str());
                S.scope = sl.entries.front().scope;
            } else {
                for (const elay::ScopeEntry& e : sl.entries) {
                    const bool warn = warn_of(e.scope);
                    if (warn) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.25f, 1.0f));
                    if (ImGui::RadioButton(e.label.c_str(), S.scope == e.scope)) S.scope = e.scope, S.scope_key.clear();
                    if (warn) ImGui::PopStyleColor();
                    if (warn && ImGui::IsItemHovered()) ImGui::SetTooltip("Far more than one piece.");
                }
            }
        }
        if (S.scope == 4) ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.4f, 1.0f), "%s (%zu)", S.scope_node.c_str(), S.scope_slots.size());

        ImGui::Spacing();
        ImGui::SeparatorText("Light");
        const MkwVkMapModel* model = ell::object_model(S.snap, it->second);
        const auto material_of = [&](const std::string& name) -> const MkwVkMapMaterial* {
            for (uint32_t i = 0; model && i < model->material_count; i++)
                if (name == model->materials[i].name) return &model->materials[i];
            return nullptr;
        };
        const std::string piece_here = S.scope == 0 && in.piece_picked ? std::string(S.sel_surf.name) : std::string();
        const auto shape_name = [&](int sl_) { return sl_ >= 0 && (size_t)sl_ < o.shape_names.size() ? o.shape_names[(size_t)sl_] : std::string(); };
        if (winner < 0) {   // a mark not made yet: its draft, then Apply
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::DragFloat("##dstrength", &S.draft_strength, 0.05f, 0.0f, 1e6f, "Strength %.2f");
            ImGui::Checkbox("Colour", &S.draft_use_colour);
            if (S.draft_use_colour) ImGui::SameLine(), ImGui::SetNextItemWidth(-FLT_MIN), ImGui::ColorEdit3("##dcol", S.draft_colour, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoLabel);
            if (primary_button(L.apply, 30.0f * u) || apply_now) {
                const std::optional<std::array<float, 3>> colour = S.draft_use_colour ? std::optional<std::array<float, 3>>(std::array<float, 3>{S.draft_colour[0], S.draft_colour[1], S.draft_colour[2]}) : std::nullopt;
                std::string said;
                if (S.scope == 2) ell::set_emissive(S.edits, 0, o.actor, S.surf.material, true, S.draft_strength, colour, "");
                else if (S.scope == 3) ell::set_emissive(S.edits, hash, "", S.surf.material, true, S.draft_strength, colour, "", "", shape_name(S.surf.shape)), said = " shape " + shape_name(S.surf.shape);
                else if (S.scope == 4) {   // (one entry for each shape of the sub-object, at most 64)
                    size_t n = 0;
                    for (int s2 : S.scope_slots)
                        if (n++ < 64 && (size_t)s2 < o.shape_materials.size()) ell::set_emissive(S.edits, hash, "", o.shape_materials[(size_t)s2], true, S.draft_strength, colour, "", "", shape_name(s2));
                    said = " sub-object " + S.scope_node + " (" + std::to_string(std::min<size_t>(n, 64)) + " shapes)";
                } else ell::set_emissive(S.edits, hash, "", S.surf.material, true, S.draft_strength, colour, "", piece_here);
                edited("emissive made: " + S.surf.material + (piece_here.empty() ? "" : " piece " + piece_here) + said + (S.scope == 2 ? " (every object of this kind)" : ""), me::detail::hash_text(hash));
                S.rt_mark = {true, hash, S.surf.material};
                const std::vector<ee::Mark> after = current_marks();
                cur.piece = piece_here, cur.shape = shape_name(S.surf.shape);
                S.emit.open_mark = ee::winning_mark(after, cur);
            }
        } else {   // a mark covers it: its strength and colour at once, the rest under More, applied as you go
            me::Emissive& e = S.edits->emissive[(size_t)winner];
            S.rt_mark = {true, hash, e.material};
            bool changed = draw_emissive_main(e);
            changed |= draw_emissive_more(e, material_of(e.material));
            if (changed) edited("emissive " + e.material, e.object ? me::detail::hash_text(e.object) : e.actor);
            S.emit.open_mark = winner;
            ImGui::Spacing();
            bool excluded = S.exclude_pending && L.exclude.shown;
            const bool removed = L.remove.shown && small_button(L.remove);
            if (L.exclude.shown) ImGui::SameLine(), excluded |= small_button(L.exclude);
            if (removed) {
                const std::string what = ee::scope_words(marks[(size_t)winner]);
                const size_t n = covers_of(winner);
                S.edits->emissive.erase(S.edits->emissive.begin() + winner);
                S.emit.open_mark = -1;
                S.cast_open = false;
                edited("emissive removed: " + S.surf.material + " (" + what + ", " + std::to_string(n) + " surfaces)", me::detail::hash_text(hash));
            } else if (excluded) {
                S.exclude_pending = false;
                ell::set_emissive(S.edits, hash, "", S.surf.material, false, 1.0f, std::nullopt, "", std::string(S.sel_surf.name));
                edited("emissive: this piece excluded: " + S.surf.material + " piece " + std::string(S.sel_surf.name), me::detail::hash_text(hash));
            }
        }
        ImGui::SameLine();
        if (small_button(L.back)) S.cast_open = false, S.emit.open_mark = -1;
    }

    // ---- the surfaces of the object, folded ----
    if (L.show_tree) {
        ImGui::Spacing();
        if (ImGui::CollapsingHeader(L.tree_header.c_str())) draw_surface_tree(o, hash);
    }

    // ---- the footer: the glowing search and the filters' count, small ----
    ImGui::Spacing();
    ImGui::Separator();
    uint64_t glow = 0;
    ImGui::TextDisabled("Glowing");
    ImGui::SameLine();
    if (ImGui::SmallButton("Prev")) glow_step(-1, &glow);
    ImGui::SameLine();
    if (ImGui::SmallButton("Next")) glow_step(1, &glow);
    if (glow) S.glow_hash = glow;
    if (!L.hidden_text.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", L.hidden_text.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hidden by the filters (Advanced).");
    }
}

bool take_frame_request(FrameRequest* out) {
    if (S.frame_req.kind == FrameRequest::kNone) return false;
    *out = S.frame_req;
    S.frame_req = FrameRequest{};
    return true;
}

void request_frame_object(uint64_t hash) { S.frame_req = FrameRequest{FrameRequest::kObject, hash, "", -1}; }

void request_frame_selection(bool has_obj, uint64_t hash) {
    if (const ell::ResolvedLight* l = selected()) S.frame_req = FrameRequest{FrameRequest::kLight, 0, l->id, -1};
    else if (S.surf.valid) S.frame_req = FrameRequest{FrameRequest::kSurface, S.surf.object, "", S.surf.shape};
    else if (has_obj) S.frame_req = FrameRequest{FrameRequest::kObject, hash, "", -1};
}

bool frame_target(const FrameRequest& r, editor_geom::Obb* box, float* min_distance, float fill_out[1], float centre[3], std::string* name) {
    *min_distance = 1.5f, fill_out[0] = 0.5f;
    if (r.kind == FrameRequest::kLight) {
        const ell::ResolvedLight* l = nullptr;
        for (const ell::ResolvedLight& m : S.merged)
            if (m.id == r.id) l = &m;
        if (!l || !l->placed) return false;
        *box = eg::Obb{};
        box->center = v3(l->position), box->half = {0.3f, 0.3f, 0.3f}, box->axis[0] = {1, 0, 0}, box->axis[1] = {0, 1, 0}, box->axis[2] = {0, 0, 1};
        *name = l->name;
        return centre[0] = l->position[0], centre[1] = l->position[1], centre[2] = l->position[2], true;
    }
    const auto it = S.objects.by_hash.find(r.hash);
    if (it == S.objects.by_hash.end()) return false;
    const ell::ObjectInfo& o = S.objects.info[it->second];
    std::vector<eg::Obb> boxes = world_boxes_of(o);
    if (boxes.empty()) return false;
    size_t pick = 0;
    if (r.kind == FrameRequest::kSurface && r.shape >= 0 && (size_t)r.shape < o.shapes.size()) {   // (the surface's own shape box: close)
        const eg::Obb b = eg::model_box_to_world(o.pose, S.rot, o.shapes[(size_t)r.shape]);
        if (b.half.x > 1e-4f && b.half.y > 1e-4f && b.half.z > 1e-4f) {
            *box = b, *name = o.actor + " / " + o.shape_materials[(size_t)r.shape];
            return centre[0] = b.center.x, centre[1] = b.center.y, centre[2] = b.center.z, true;
        }
    }
    for (size_t i = 1; i < boxes.size(); i++)
        if (eg::obb_volume(boxes[i]) > eg::obb_volume(boxes[pick])) pick = i;
    *box = o.has_bound ? eg::object_obb(o.pose, S.rot, o.bound_min, o.bound_max) : boxes[pick];
    *min_distance = 3.0f;
    *name = o.actor;
    return centre[0] = box->center.x, centre[1] = box->center.y, centre[2] = box->center.z, true;
}

bool take_pending_ui_click(float* x, float* y) {
    const bool was = S.ui_click_pending;
    S.ui_click_pending = false;
    *x = S.ui_click_x, *y = S.ui_click_y;
    return was;
}

uint64_t take_glow_choice() {
    const uint64_t h = S.glow_hash;
    S.glow_hash = 0;
    return h;
}

bool take_pending_click(float* x, float* y) {
    const bool was = S.click_pending;
    S.click_pending = false;
    *x = S.click_x, *y = S.click_y;
    return was;
}

/// The ray tracing values of the selected light and of the emissive marks of the selected object, for the log
static void report_rt(bool has_obj, uint64_t hash) {
    const auto beam_text = [](const me::Beam& b) {
        char t[200];
        std::snprintf(t, sizeof t, "spread %.1f, direction %s tilt %.1f %.1f, side %s, reach %.2f", (double)b.spread, me::emit_mode_name(b.mode), (double)b.tilt[0], (double)b.tilt[1],
                      me::emit_side_name(b.side), (double)b.reach);
        return std::string(t);
    };
    if (const ell::ResolvedLight* l = selected()) {
        logf("vk: map editor: report: rt light %s: size %.3f, strength %.3f, shadows %d, %s%s", l->name.c_str(), (double)l->rt.size, (double)l->rt.strength, l->rt.shadows,
             beam_text(l->rt.beam).c_str(), l->rt.is_default() ? " (all defaults)" : "");
    } else {
        logf("vk: map editor: report: rt light: none selected");
    }
    const auto it = has_obj ? S.objects.by_hash.find(hash) : S.objects.by_hash.end();
    if (!S.edits || it == S.objects.by_hash.end()) return;
    const ell::ObjectInfo& o = S.objects.info[it->second];
    for (const me::Emissive& e : S.edits->emissive) {
        if (!(e.object == hash || (!e.object && e.actor == o.actor))) continue;
        eg::EmitFace f;
        std::string shape;
        char face[260] = "no shape box uses this material";
        if (ell::emissive_face(o, e.material, S.rot, &f, &shape))
            std::snprintf(face, sizeof face, "emitting face of %s: centre %.3f %.3f %.3f, normal %.3f %.3f %.3f, %.3f x %.3f m (half sizes), %s", shape.c_str(), (double)f.centre.x,
                          (double)f.centre.y, (double)f.centre.z, (double)f.normal.x, (double)f.normal.y, (double)f.normal.z, (double)f.hu, (double)f.hv,
                          f.cube_like ? "three alike sides: a guess" : f.near_square ? "nearly square: a weak guess" : "a clear face");
        logf("vk: map editor: report: rt emissive %s / %s: blur %.2f, %s, condition '%s'; %s", e.target().c_str(), e.material.c_str(), (double)e.blur, beam_text(e.beam).c_str(),
             e.condition.c_str(), face);
    }
}

bool script_verb(const std::string& verb, const std::string& args, bool has_obj, uint64_t hash) {
    if (!ell::light_verb(verb)) return false;
    const std::vector<std::string> w = ell::split_words(args);
    ensure_merged();
    if (verb == "select-light") {
        ell::Source src;
        ell::source_from_token(w[0], &src);
        const std::string what = ell::rest_after_words(args, 1);
        const int i = ell::find_light(S.merged, src, what);
        if (i < 0) say("vk: map editor: script: no light matches %s", args);
        else select_light(S.merged[(size_t)i]);
    } else if (verb == "set") {
        ell::Field f;
        ell::field_from(w[0], &f);
        ell::EditValue ev;
        const int n = ell::field_info(f).count;
        for (int i = 0; i < n; i++) ell::word_float(w[(size_t)i + 1], &ev.f[i]);
        if (f == ell::Field::kEnabled) ell::word_switch(w[1], &ev.on);
        if (f == ell::Field::kLabel) ev.text = ell::rest_after_words(args, 1);
        if (f == ell::Field::kRtShadows) ell::word_switch(w[1], &ev.on);
        if (f == ell::Field::kRtMode || f == ell::Field::kRtSide) ev.text = w[1];
        if (!edit_selected(f, ev)) say("vk: map editor: script: set: no light selected, or this field is not for it: %s", args);
    } else if (verb == "add-light") {
        bool ok = false;
        me::LightKind kind = w.empty() ? me::LightKind::kPoint : kind_from_word(w[0], &ok);
        const std::string bone = ok ? ell::rest_after_words(args, 1) : ell::rest_after_words(args, 0);
        const auto it = has_obj ? S.objects.by_hash.find(hash) : S.objects.by_hash.end();
        if (!S.edits || it == S.objects.by_hash.end()) return say("vk: map editor: script: add-light: no object selected (%s)", args), true;
        const std::string id = ell::add_user_light(S.edits, kind, hash, bone, &S.objects.info[it->second], nullptr, S.exposure);
        edited("added on " + S.objects.info[it->second].actor + (bone.empty() ? "" : " bone " + bone), id);
        remerge();
        S.has_sel = true, S.sel_source = ell::Source::kUser, S.sel_id = id, S.light_selected = S.scroll_pending = true;
    } else if (verb == "disable-light" || verb == "enable-light") {
        ell::EditValue ev;
        ev.on = verb == "enable-light";
        if (!edit_selected(ell::Field::kEnabled, ev)) say("vk: map editor: script: %s: no light selected", verb);
    } else if (verb == "reset-light" || verb == "delete-light" || verb == "duplicate-light") {
        const ell::ResolvedLight* l = selected();
        if (!l || !S.edits) return say("vk: map editor: script: %s: no light selected", verb), true;
        const ell::ResolvedLight cur = *l;
        if (verb == "reset-light" && cur.game_index >= 0) {
            ell::reset_override(S.edits, S.game[(size_t)cur.game_index].key);
            edited("reset", cur.id);
        } else if (verb == "delete-light" && cur.user) {
            ell::delete_user_light(S.edits, cur.id);
            edited("deleted", cur.id);
            S.has_sel = false;
        } else if (verb == "duplicate-light" && cur.user) {
            const std::string id = ell::duplicate_user_light(S.edits, cur.id);
            edited("duplicated as " + id, cur.id);
            remerge();
            S.sel_id = id;
        } else {
            say("vk: map editor: script: %s: not for this light", verb);
        }
        remerge();
    } else if (verb == "markers") {
        ell::Source src;
        bool on;
        ell::source_from_token(w[0], &src), ell::word_switch(w[1], &on);
        S.kinds_on[(int)src] = on;
        logf("vk: map editor: markers: %s %s", ell::source_token(src), on ? "on" : "off");
    } else if (verb == "calibrate") {
        bool on = false;
        const std::string &name = w[0], &value = w[1];
        if (name == "rotation-order") eg::rot_order_from(value, &S.rot.order);
        else if (name == "rotation-negate") ell::word_switch(value, &on), S.rot.negate = on;
        else if (name == "rect-extent") S.rect.whole_extent = value == "whole";
        else if (name == "rect-normal") S.rect.flip_normal = value == "minus";
        else if (name == "boxes") ell::word_switch(value, &on), S.boxes_near = on;
        else if (name == "box-distance") ell::word_float(value, &S.box_distance);
        else if (name == "box-max-side") ell::word_float(value, &S.box_max_side);
        log_cal_if_changed();
        logf("vk: map editor: boxes of the objects near: %s, within %.0f m", S.boxes_near ? "on" : "off", (double)S.box_distance);
    } else if (verb == "emissive") {
        const auto it = has_obj ? S.objects.by_hash.find(hash) : S.objects.by_hash.end();
        if (!S.edits || it == S.objects.by_hash.end()) return say("vk: map editor: script: emissive: no object selected (%s)", args), true;
        if (w.size() == 2 && w[1] == "off") {
            ell::remove_emissive(S.edits, hash, "", w[0]);
            edited("emissive removed: " + w[0], me::detail::hash_text(hash));
        } else {
            float strength = 1.0f, c[3] = {1, 1, 1};
            if (w.size() >= 2) ell::word_float(w[1], &strength);
            std::optional<std::array<float, 3>> colour;
            if (w.size() == 5) {
                for (int i = 0; i < 3; i++) ell::word_float(w[(size_t)i + 2], &c[i]);
                colour = std::array<float, 3>{c[0], c[1], c[2]};
            }
            ell::set_emissive(S.edits, hash, "", w[0], true, strength, colour, "");
            edited("emissive made: " + w[0] + " strength " + me::detail::float_text(strength), me::detail::hash_text(hash));
        }
        S.rt_mark = {true, hash, w[0]};
        S.stale = true;
    } else if (verb == "emissive-set") {
        const auto it = has_obj ? S.objects.by_hash.find(hash) : S.objects.by_hash.end();
        me::Emissive* own = S.edits && it != S.objects.by_hash.end() ? S.edits->find_emissive(hash, "", w[0]) : nullptr;
        if (!own && S.edits && it != S.objects.by_hash.end()) own = S.edits->find_emissive(0, S.objects.info[it->second].actor, w[0]);
        if (!own) return say("vk: map editor: script: emissive-set: no emissive mark %s on the selected object", w[0]), true;
        float f[2] = {0, 0};
        for (size_t i = 0; i < 2 && i + 2 < w.size(); i++) ell::word_float(w[i + 2], &f[i]);
        const std::string text = w[1] == "condition" ? ell::rest_after_words(args, 2) : w.size() > 2 ? w[2] : "";
        if (!ell::set_emissive_field(own, w[1], f, text)) say("vk: map editor: script: emissive-set: not applied: %s", args);
        else edited("emissive " + own->material + " " + w[1], own->object ? me::detail::hash_text(own->object) : own->actor);
        S.rt_mark = {true, hash, w[0]};
        S.stale = true;
    } else if (verb == "filter" && w.size() >= 2) {   // filter <class> on|off: shadow-only capture-only special water decal translucent cutout solid scenery enemy character prop nomodel glow
        static const char* const mats[] = {"shadow-only", "capture-only", "special", "water", "decal", "translucent", "cutout", "solid"};
        static const char* const kinds[] = {"scenery", "enemy", "character", "prop"};
        const bool on = w[1] == "on";
        bool found = false;
        for (int i = 0; i < 8; i++)
            if (w[0] == mats[i]) S.filters.material[i] = on, found = true;
        for (int i = 0; i < 4; i++)
            if (w[0] == kinds[i]) S.filters.kind[i] = on, found = true;
        if (w[0] == "nomodel") S.filters.without_model = on, found = true;
        if (w[0] == "glow") S.filters.only_emissive = on, found = true;
        S.filters_stale = true, S.glow_at = -1;
        refresh_filter_counts();
        logf("vk: map editor: filter %s %s%s: hidden now %u of %u objects, %u surfaces", w[0].c_str(), w[1].c_str(), found ? "" : " (unknown class)", S.hidden_objects, S.total_objects, S.hidden_surfaces);
    } else if (verb == "glow") {   // glow next|prev: the walk through the glowing surfaces; the object it chose is selected by vk_editor.cpp's glow verb
        uint64_t hash = 0;
        S.glow_hash = glow_step(!w.empty() && w[0] == "prev" ? -1 : 1, &hash) ? hash : 0;
    } else if (verb == "set-kind") {
        const ell::ResolvedLight* l = selected();
        if (!l || !l->user || !S.edits || l->user_index < 0) return say("vk: map editor: script: set-kind: no light of yours is selected (%s)", args), true;
        set_user_kind(l->user_index, w[0] == "spot" ? me::LightKind::kSpot : w[0] == "rectangle" ? me::LightKind::kRectangle : me::LightKind::kPoint);
    } else if (verb == "ui-click") {   // (a mouse click at the centre of a widget of the panel as last drawn: the real mouse path through ImGui)
        const float* r = S.reload_rect;
        if (w[0] == "reload" && r[2] > r[0]) S.ui_click_pending = true, S.ui_click_x = (r[0] + r[2]) * 0.5f, S.ui_click_y = (r[1] + r[3]) * 0.5f;
        else say("vk: map editor: script: ui-click: %s is not drawn (the panel is hidden, or not on the Lights tab)", w[0]);
    } else if (verb == "frame") {   // (what the F key does)
        request_frame_selection(has_obj, hash);
    } else if (verb == "show-rt") {
        S.show_rt = true, S.tab_request = 2;
    } else if (verb == "reload-map") {
        if (S.save_hook) S.save_hook();
        const int ticket = host && host->version >= 39 && host->live_reload_map ? host->live_reload_map() : 0;
        logf("vk: map editor: script: reload-map: %s", ticket ? "asked" : "this host cannot reload this map");
    } else if (verb == "rt-report") {
        report_rt(has_obj, hash);
    } else if (verb == "ambient") {
        if (!S.edits) return true;
        me::Ambient a = S.edits->ambient;
        me::ambient_mode_from(w[0], &a.mode);
        float f;
        if (a.mode == me::AmbientMode::kFixed) {
            const bool two = w.size() >= 7;
            for (int i = 0; i < 3; i++) {
                ell::word_float(w[(size_t)i + 1], &a.top[i]);
                if (two) ell::word_float(w[(size_t)i + 4], &a.bottom[i]);
                else a.bottom[i] = a.top[i];
            }
            if ((w.size() == 5 || w.size() == 8) && ell::word_float(w.back(), &f)) a.intensity = f;
        } else if (a.mode == me::AmbientMode::kSkyAverage && w.size() == 2 && ell::word_float(w[1], &f)) {
            a.intensity = f;
        }
        S.edits->ambient = a;
        edited(std::string("ambient mode ") + me::ambient_mode_name(a.mode), "ambient");
    } else if (verb == "drag") {
        Handle h;
        S.gizmo_frame = std::find(w.begin() + 2, w.end(), "frame") != w.end();
        View v = S.view;
        v.fine = std::find(w.begin() + 2, w.end(), "fine") != w.end();
        float metres = 0;
        ell::word_float(w[1], &metres);
        const int axis = w[0] == "x" ? 0 : w[0] == "y" ? 1 : 2;
        if (!handle_of(v, &h)) return say("vk: map editor: script: drag: no light is selected, or its handle is not in the picture (%s)", args), true;
        // (a press on the arrow's 60 percent, then the mouse taken to the pixel metres further along the axis: through the code the mouse's drag goes through)
        const eg::V from = eg::add(h.origin, eg::mul(h.axis[axis], 0.4f * h.length)), to = eg::add(from, eg::mul(h.axis[axis], metres));
        ImVec2 p0, p1;
        const auto inside = [&](const ImVec2& p) { return p.x >= (float)v.rect.x && p.x < (float)(v.rect.x + v.rect.w) && p.y >= (float)v.rect.y && p.y < (float)(v.rect.y + v.rect.h); };
        if (!project_point(v, from, &p0) || !project_point(v, to, &p1) || !inside(p0) || !inside(p1))   // (a mouse cannot be taken out of the picture)
            return say("vk: map editor: script: drag: the handle or its end is out of the picture (%s)", args), true;
        v.cursor = true, v.cursor_x = p0.x, v.cursor_y = p0.y;
        if (!gizmo_press(p0.x, p0.y, v)) return say("vk: map editor: script: drag: the press did not take the arrow (%s)", args), true;
        v.cursor_x = p1.x, v.cursor_y = p1.y;
        gizmo_update(v, true);
        gizmo_update(v, false);
    } else if (verb == "depth-actor") {
        float x, y, dx = 0, dy = 0;
        if (w.size() == 3) ell::word_float(w[1], &dx), ell::word_float(w[2], &dy);
        if (!pixel_of_actor(w[0], &x, &y)) return say("vk: map editor: script: no box of the actor %s is in the picture", w[0]), true;
        S.depth_pending = true, S.depth_x = x + dx, S.depth_y = y + dy, S.depth_actor_on = true;
        for (uint32_t i = 0; i < S.objects.info.size(); i++)
            if (S.objects.info[i].actor == w[0]) S.depth_actor_hash = S.snap->objects[i].hash;   // (any instance: the nearest one in the picture is checked below)
        float best = FLT_MAX;
        for (uint32_t i = 0; i < S.objects.info.size(); i++) {
            const ell::ObjectInfo& o = S.objects.info[i];
            if (o.actor != w[0] || !o.has_bound) continue;
            const me::ProjectResult r = me::project(S.view.view_proj, main_centre(o), S.view.conv, S.view.rect);
            const float dist = editor_logic::distance_between(S.view.eye, o.pose.position);
            if (r.status == me::ProjectStatus::kOk && dist < best) best = dist, S.depth_actor_hash = S.snap->objects[i].hash;
        }
        logf("vk: map editor: depth-actor: %s at the pixel %.0f, %.0f", w[0].c_str(), (double)(x + dx), (double)(y + dy));
    } else if (verb == "add-light-at-pick") {
        bool on_object = false;
        me::LightKind kind = me::LightKind::kPoint;
        for (const std::string& x : w) {
            bool ok;
            const me::LightKind k = kind_from_word(x, &ok);
            if (ok) kind = k;
            on_object = on_object || x == "object";
        }
        if (!add_light_at_pick(on_object, kind)) say("vk: map editor: script: add-light-at-pick: no clicked point yet (%s)", args);
    } else if (verb == "move-light-to-pick") {
        if (!S.pick_has || !move_selected_to(S.pick_point, S.pick_exact ? "exact" : "approximate")) say("vk: map editor: script: move-light-to-pick: no light selected, or no clicked point (%s)", args);
    } else if (verb == "move-light-to-next-click") {
        S.move_next_click = S.has_sel;
        logf("vk: map editor: the selected light moves to the next click: %s", S.move_next_click ? "armed" : "no light is selected");
    } else if (verb == "in-view") {
        struct Seen { uint32_t i; float d, x, y; };
        std::vector<Seen> seen;
        for (uint32_t i = 0; i < S.objects.info.size() && S.view.have_eye; i++) {
            const ell::ObjectInfo& o = S.objects.info[i];
            const me::ProjectResult r = me::project(S.view.view_proj, main_centre(o), S.view.conv, S.view.rect);
            if (r.status == me::ProjectStatus::kOk && !o.shapes.empty()) seen.push_back({i, editor_logic::distance_between(S.view.eye, o.pose.position), r.x, r.y});
        }
        std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.d < b.d; });
        for (size_t n = 0; n < seen.size() && n < 80; n++) {
            const ell::ObjectInfo& o = S.objects.info[seen[n].i];
            logf("vk: map editor: in-view: %s %016llx pixel %.0f %.0f distance %.2f boxes %zu", o.actor.c_str(), (unsigned long long)S.snap->objects[seen[n].i].hash, (double)seen[n].x,
                 (double)seen[n].y, (double)seen[n].d, o.shapes.size());
        }
    } else if (verb == "hover-actor" || verb == "click-actor") {
        float x, y;
        float dx = 0, dy = 0;
        if (w.size() == 3) ell::word_float(w[1], &dx), ell::word_float(w[2], &dy);
        if (!pixel_of_actor(w[0], &x, &y)) return say("vk: map editor: script: no box of the actor %s is in the picture", w[0]), true;
        if (verb == "hover-actor") S.hover_fake = true, S.hover_x = x + dx, S.hover_y = y + dy;
        else S.click_pending = true, S.click_x = x + dx, S.click_y = y + dy;
        logf("vk: map editor: %s: %s at the pixel %.0f, %.0f", verb.c_str(), w[0].c_str(), (double)(x + dx), (double)(y + dy));
    } else if (verb == "select-nearest") {   // select-nearest placed|rig|...: the nearest light of that source the game ships, selected; its place and name logged
        ell::Source src;
        ell::source_from_token(w.empty() ? "placed" : w[0], &src);
        float best = FLT_MAX;
        const ell::ResolvedLight* pick = nullptr;
        for (const ell::ResolvedLight& m : S.merged) {
            if (m.source != src || !m.placed) continue;
            const float d = S.view.have_eye ? editor_logic::distance_between(S.view.eye, m.position) : 0.0f;
            if (d < best) best = d, pick = &m;
        }
        if (!pick) say("vk: map editor: script: select-nearest: no light of that source (%s)", args);
        else {
            logf("vk: map editor: nearest %s light: %s at %.3f %.3f %.3f (%.1f m)", w[0].c_str(), pick->name.c_str(), (double)pick->position[0], (double)pick->position[1], (double)pick->position[2], (double)best);
            select_light(*pick);
        }
    } else if (verb == "hover-world" || verb == "click-world") {   // hover-world|click-world X Y Z: the pixel where a world point is, hovered or clicked (a click chosen from what the picture shows)
        float p3[3] = {0, 0, 0};
        for (size_t i = 0; i < 3 && i < w.size(); i++) ell::word_float(w[i], &p3[i]);
        if (!S.view.have_eye) return logf("vk: map editor: script: %s: no camera yet (%s)", verb.c_str(), args.c_str()), true;
        const me::ProjectResult r = me::project(S.view.view_proj, me::Vec3{p3[0], p3[1], p3[2]}, S.view.conv, S.view.rect);
        if (r.status != me::ProjectStatus::kOk) return say("vk: map editor: script: the point is not in the picture (%s)", args), true;
        if (verb == "hover-world") S.hover_fake = true, S.hover_x = r.x, S.hover_y = r.y;
        else S.click_pending = true, S.click_x = r.x, S.click_y = r.y;
        logf("vk: map editor: %s %.2f %.2f %.2f: the pixel %.0f, %.0f", verb.c_str(), (double)p3[0], (double)p3[1], (double)p3[2], (double)r.x, (double)r.y);
    } else if (verb == "camera") {   // camera X Y Z TX TY TZ: the free camera put at a pose (the eye and the point it looks at), as a flight's last step
        float v6[6] = {0, 0, 0, 0, 0, 1};
        for (size_t i = 0; i < 6 && i < w.size(); i++) ell::word_float(w[i], &v6[i]);
        if (!host || host->version < 41 || !host->editor_camera || !host->editor_camera(v6, v6 + 3)) say("vk: map editor: script: camera: refused (the user is driving it): %s", args);
        else logf("vk: map editor: camera set: eye %.2f %.2f %.2f looking at %.2f %.2f %.2f", (double)v6[0], (double)v6[1], (double)v6[2], (double)v6[3], (double)v6[4], (double)v6[5]);
    } else if (verb == "reach") {   // reach <metres>: the Reach field of the selected light
        float m = 0;
        if (!w.empty() && ell::word_float(w[0], &m)) {
            ell::EditValue ev;
            ev.f[0] = els::intensity_for_reach(m, S.exposure);
            if (!edit_selected(ell::Field::kIntensity, ev)) say("vk: map editor: script: reach: no light selected (%s)", args);
        }
    } else if (verb == "goto-class") {   // goto-class water|translucent|decal: the object nearest the eye that has a shape of that class: selected, and the camera flies there
        const int want = w.empty() ? -1 : w[0] == "water" ? ef::kWater : w[0] == "decal" ? ef::kDecal : ef::kTranslucent;
        float best = FLT_MAX;
        uint32_t best_i = 0;
        int best_slot = -1;
        for (uint32_t i = 0; i < S.objects.info.size() && S.view.have_eye; i++) {
            const ell::ObjectInfo& o = S.objects.info[i];
            for (size_t k = 0; k < o.shape_class.size() && k < o.shapes.size(); k++) {
                if (o.shape_class[k] != want) continue;
                const eg::Obb b = eg::model_box_to_world(o.pose, S.rot, o.shapes[k]);
                const float d = eg::length(eg::sub(b.center, eg::V{S.view.eye.x, S.view.eye.y, S.view.eye.z}));
                if (d < best && d > 2.0f) best = d, best_i = i, best_slot = (int)k;
            }
        }
        if (best_slot < 0) return say("vk: map editor: script: goto-class: no %s surface in this scene", w.empty() ? "" : w[0]), true;
        const ell::ObjectInfo& o = S.objects.info[best_i];
        uint64_t h = S.snap->objects[best_i].hash;
        tree_select(h, best_slot, 3, nullptr);
        S.glow_hash = h;
        logf("vk: map editor: goto-class %s: %s / %s (%.1f m away)", w[0].c_str(), o.actor.c_str(), (size_t)best_slot < o.shape_materials.size() ? o.shape_materials[(size_t)best_slot].c_str() : "?", (double)best);
    } else if (verb == "teleport-link") {   // teleport-link <actor>: Link is put at the centre of the largest shape box of the nearest object of that actor (the Temple of Time's hall)
        float best_vol = -1;
        eg::V at{0, 0, 0};
        if (w.size() == 3) {   // teleport-link X Y Z: a point the caller chose from data (the hall's floor)
            float p3[3] = {0, 0, 0};
            for (size_t i = 0; i < 3; i++) ell::word_float(w[i], &p3[i]);
            at = eg::V{p3[0], p3[1], p3[2]}, best_vol = 1;
        }
        for (uint32_t i = 0; i < S.objects.info.size() && w.size() != 3; i++) {
            const ell::ObjectInfo& o = S.objects.info[i];
            if (w.empty() || o.actor != w[0]) continue;
            for (const eg::Obb& b : world_boxes_of(o))
                if (eg::obb_volume(b) > best_vol) best_vol = eg::obb_volume(b), at = b.center;
        }
        const float pos[3] = {at.x, at.y, at.z};
        if (best_vol < 0 || !host || host->version < 46 || !host->editor_teleport || !host->editor_teleport(pos)) say("vk: map editor: script: teleport-link: nothing to go to (%s)", args);
        else logf("vk: map editor: Link asked to be put at %.2f %.2f %.2f (the centre of %s's largest shape box)", (double)pos[0], (double)pos[1], (double)pos[2], w[0].c_str());
    } else if (verb == "surface") {   // surface <actor> <material part>: the nearest object of the actor with such a material, its first such shape selected (the whole shape), the camera flies there
        if (w.size() < 2) return say("vk: map editor: script: surface needs an actor and a material part (%s)", args), true;
        float best = FLT_MAX;
        uint32_t best_i = 0;
        int best_slot = -1;
        for (uint32_t i = 0; i < S.objects.info.size() && S.view.have_eye; i++) {
            const ell::ObjectInfo& o = S.objects.info[i];
            if (o.actor != w[0]) continue;
            for (size_t k = 0; k < o.shape_materials.size(); k++)
                if (o.shape_materials[k].find(w[1]) != std::string::npos) {
                    const float d = editor_logic::distance_between(S.view.eye, o.pose.position);
                    if (d < best) best = d, best_i = i, best_slot = (int)k;
                    break;
                }
        }
        if (best_slot < 0) return say("vk: map editor: script: surface: no such object and material (%s)", args), true;
        const uint64_t h = S.snap->objects[best_i].hash;
        tree_select(h, best_slot, 0, nullptr);
        S.glow_hash = h;
        logf("vk: map editor: surface: %s / %s selected, %.1f m away", w[0].c_str(), S.objects.info[best_i].shape_materials[(size_t)best_slot].c_str(), (double)best);
    } else if (verb == "mark") {   // mark N: the Nth mark of the list as a click on its row takes it (nearest piece selected, the camera flies there, its card opens)
        mark_select(w.empty() ? 0 : std::atoi(w[0].c_str()));
    } else if (verb == "exclude-piece") {   // the card's button
        S.exclude_pending = true;
    } else if (verb == "remove-mark") {   // remove-mark N: the delete button of a row
        const int n = w.empty() ? -1 : std::atoi(w[0].c_str());
        if (S.edits && n >= 0 && (size_t)n < S.edits->emissive.size()) {
            S.edits->emissive.erase(S.edits->emissive.begin() + n);
            S.emit.open_mark = -1;
            edited("emissive removed (script): mark " + std::to_string(n), "marks");
        }
    } else if (verb == "cast-open") {   // the card's Cast light button, without Apply
        S.cast_open = true;
    } else if (verb == "cast-light") {
        S.cast_pending = true;
    } else if (verb == "scope") {   // scope 0|1|2|3: the card's scope
        S.scope = w.empty() ? 0 : std::atoi(w[0].c_str()), S.scope_key.clear();
    } else if (verb == "tab") {
        static const char* const names[] = {"map", "selection", "lights", "scene", "calibration"};
        for (int i = 0; i < 5; i++)
            if (w[0] == names[i]) S.tab_request = i;
    } else if (verb == "hover") {
        S.hover_fake = w[0] != "off";
        if (S.hover_fake) std::sscanf(w[0].c_str(), "%f,%f", &S.hover_x, &S.hover_y);
        logf("vk: map editor: hover: %s", S.hover_fake ? args.c_str() : "the real cursor");
    } else if (verb == "windows") {
        bool on = true;
        ell::word_switch(w[0], &on);
        S.windows_hidden = !on;
        logf("vk: map editor: windows: %s", on ? "shown" : "hidden");
    }
    return true;
}

void report(bool has_obj, uint64_t hash) {
    ensure_merged();
    const auto n = ell::count_by_source(S.merged);
    logf("vk: map editor: report: lights: placed %zu, object %zu, baked-point %zu, baked-spot %zu, baked-rect %zu, user %zu (%zu in all)%s%s", n[0], n[1], n[2], n[3], n[4], n[5],
         S.merged.size(), S.snap && S.snap->lighting && S.snap->lighting->reason[0] ? "; the lighting was not read: " : "",
         S.snap && S.snap->lighting ? S.snap->lighting->reason : (S.snap ? "no lighting in this host" : ""));
    logf("vk: map editor: report: lights in range of the markers: placed %u, object %u, baked-point %u, baked-spot %u, baked-rect %u, user %u", S.counts.in_range[0],
         S.counts.in_range[1], S.counts.in_range[2], S.counts.in_range[3], S.counts.in_range[4], S.counts.in_range[5]);
    logf("vk: map editor: report: light markers inside the picture: placed %u, object %u, baked-point %u, baked-spot %u, baked-rect %u, user %u; drawn clear of the windows "
         "(last frame): %u %u %u %u %u %u; markers on: %d%d%d%d%d%d; boxes drawn %u",
         S.counts.drawn[0], S.counts.drawn[1], S.counts.drawn[2], S.counts.drawn[3], S.counts.drawn[4], S.counts.drawn[5], S.drawn[0], S.drawn[1], S.drawn[2], S.drawn[3],
         S.drawn[4], S.drawn[5], S.kinds_on[0], S.kinds_on[1], S.kinds_on[2], S.kinds_on[3], S.kinds_on[4], S.kinds_on[5], S.boxes_drawn);
    logf("vk: map editor: report: calibration: rotation order %s negate %d, rect-extent %s, rect-normal %s, boxes near %s, windows %s", eg::rot_order_name(S.rot.order), S.rot.negate,
         S.rect.whole_extent ? "whole" : "half", S.rect.flip_normal ? "minus" : "plus", S.boxes_near ? "on" : "off", S.windows_hidden ? "hidden" : "shown");
    if (const ell::ResolvedLight* l = selected()) {
        logf("vk: map editor: report: selected light: source=%s index=%zu id=%s name=%s kind=%s frame=%s enabled=%d changed=%d placed=%d position=%.3f %.3f %.3f "
             "direction=%.3f %.3f %.3f color=%.4g %.4g %.4g intensity=%.4g range=%.4g radius=%.4g inner=%.4g outer=%.4g extent=%.4g %.4g half_extent=%.4g %.4g",
             ell::source_token(l->source), l->source_index, l->id.c_str(), l->name.c_str(), ell::kind_name(l->kind), l->frame.c_str(), l->enabled, l->changed, l->placed,
             (double)l->position[0], (double)l->position[1], (double)l->position[2], (double)l->direction[0], (double)l->direction[1], (double)l->direction[2],
             (double)l->local.color[0], (double)l->local.color[1], (double)l->local.color[2], (double)l->local.intensity, (double)l->local.range, (double)l->local.radius,
             (double)l->local.inner, (double)l->local.outer, (double)l->local.extent[0], (double)l->local.extent[1], (double)l->half_extent[0], (double)l->half_extent[1]);
    } else {
        logf("vk: map editor: report: selected light: none");
    }
    logf("vk: map editor: report: clicked point: %s%s", S.pick_has ? (std::to_string(S.pick_point[0]) + " " + std::to_string(S.pick_point[1]) + " " + std::to_string(S.pick_point[2])).c_str() : "none",
         S.pick_has ? (S.pick_exact ? " (exact: the depth)" : " (approximate: the ray's hit on a box)") : "");
    {   // (the lights live in the game: each light's state, the object that stands for it, and what the host says)
        MkwVkLiveInfo li;
        if (host && host->version >= 39 && host->live_info && S.snap) {
            host->live_info(S.snap->scene, &li);
            logf("vk: map editor: report: live lights: %s, generation %u, free spares %d spots %d points%s%s", li.available ? "on" : "off", li.generation, li.spares_free[1], li.spares_free[0],
                 li.reason[0] ? "; " : "", li.reason);
        } else {
            logf("vk: map editor: report: live lights: this host has no live lights");
        }
        for (const ell::ResolvedLight& l : S.merged) {
            if (!l.user && !l.changed) continue;
            bool spare = false;
            const std::string object = S.live.object_of(l.id, &spare);
            char seen[260] = "";
            MkwVkLiveLight ll;
            if (!object.empty() && host && host->version >= 39 && host->live_read(S.snap->scene, object.c_str(), &ll) && ll.found)
                std::snprintf(seen, sizeof seen, "; the game's object at %#llx: position %.3f %.3f %.3f, intensity %.3f, colour %.3f %.3f %.3f (stored over its luma), range %.3f", (unsigned long long)ll.object,
                              (double)ll.position[0], (double)ll.position[1], (double)ll.position[2], (double)ll.intensity, (double)ll.color[0], (double)ll.color[1], (double)ll.color[2], (double)ll.range);
            logf("vk: map editor: report: live light %s (%s): %s%s%s; editor position %.3f %.3f %.3f, intensity %.3f%s", l.id.c_str(), ell::kind_name(l.kind), editor_live::state_word(S.live.state_of(l.id)),
                 object.empty() ? "" : ", object ", object.empty() ? "" : (object + (spare ? " (a spare)" : "")).c_str(), (double)l.position[0], (double)l.position[1], (double)l.position[2],
                 (double)l.local.intensity, seen);
        }
    }
    if (S.edits) {
        logf("vk: map editor: report: file content: %zu lights, %zu overrides, %zu emissive entries, ambient %s (top %.3f %.3f %.3f, bottom %.3f %.3f %.3f, intensity %.3f); %zu named in the file and not in the scene, %zu stale",
             S.edits->lights.size(), S.edits->overrides.size(), S.edits->emissive.size(), me::ambient_mode_name(S.edits->ambient.mode), (double)S.edits->ambient.top[0],
             (double)S.edits->ambient.top[1], (double)S.edits->ambient.top[2], (double)S.edits->ambient.bottom[0], (double)S.edits->ambient.bottom[1],
             (double)S.edits->ambient.bottom[2], (double)S.edits->ambient.intensity, S.report.missing.size(), S.report.stale.size());
        for (const me::UserLight& u : S.edits->lights)
            logf("vk: map editor: report: user light %s kind=%s on=%s position=%.3f %.3f %.3f color=%.3f %.3f %.3f intensity=%.3f enabled=%d label=%s", u.id.c_str(), me::light_kind_name(u.kind),
                 u.anchor.world ? "world" : (me::detail::hash_text(u.anchor.object) + (u.anchor.bone.empty() ? "" : "/" + u.anchor.bone)).c_str(), (double)u.position[0],
                 (double)u.position[1], (double)u.position[2], (double)u.color[0], (double)u.color[1], (double)u.color[2], (double)u.intensity, u.enabled, u.label.c_str());
        for (const ell::ResolvedLight& l : S.merged) {   // (the numbers behind a user light's world position: resolved = object transform x offset)
            const ell::ObjectInfo* o = l.user && l.object ? S.objects.find(l.object) : nullptr;
            if (!o) continue;
            const eg::V again = eg::object_point(o->pose, S.rot, v3(l.local.position));
            logf("vk: map editor: report: light %s fixed to %s: object translate %.3f %.3f %.3f rotate %.3f %.3f %.3f scale %.2f %.2f %.2f; its model's bound centre %.3f %.3f %.3f; "
                 "offset %.3f %.3f %.3f; resolved world %.3f %.3f %.3f; object transform x offset recomputed %.3f %.3f %.3f",
                 l.id.c_str(), o->actor.c_str(), (double)o->pose.position[0], (double)o->pose.position[1], (double)o->pose.position[2], (double)o->pose.rotation[0],
                 (double)o->pose.rotation[1], (double)o->pose.rotation[2], (double)o->pose.scale[0], (double)o->pose.scale[1], (double)o->pose.scale[2],
                 (double)((o->bound_min[0] + o->bound_max[0]) * 0.5f), (double)((o->bound_min[1] + o->bound_max[1]) * 0.5f), (double)((o->bound_min[2] + o->bound_max[2]) * 0.5f),
                 (double)l.local.position[0], (double)l.local.position[1], (double)l.local.position[2], (double)l.position[0], (double)l.position[1], (double)l.position[2],
                 (double)again.x, (double)again.y, (double)again.z);
        }
        for (const me::Override& o : S.edits->overrides)
            logf("vk: map editor: report: override %s%s%s%s", o.key.identity().c_str(), o.disabled ? " disabled" : "",
                 o.intensity ? (" intensity=" + me::detail::float_text(*o.intensity)).c_str() : "", o.color ? " color" : "");
        for (const me::Emissive& e : S.edits->emissive)
            logf("vk: map editor: report: emissive %s / %s enabled=%d strength=%.3f%s texture=%s", e.target().c_str(), e.material.c_str(), e.enabled, (double)e.strength,
                 e.color ? " colour" : "", e.texture.empty() ? "(own)" : e.texture.c_str());
        for (const std::string& m : S.report.missing) logf("vk: map editor: report: missing: %s", m.c_str());
    }
    if (has_obj) {
        const auto it = S.objects.by_hash.find(hash);
        const MkwVkMapModel* model = it != S.objects.by_hash.end() ? ell::object_model(S.snap, it->second) : nullptr;
        if (model) {
            uint32_t by_option = 0, by_map = 0, by_values = 0;
            for (uint32_t i = 0; i < model->material_count; i++)
                by_option += model->materials[i].by_option, by_map += model->materials[i].by_map, by_values += model->materials[i].by_values;
            logf("vk: map editor: report: selected object's model %s/%s: %u shapes, %u materials (emission by option %u, by map %u, by values %u), %u bones, bound %d%s%s", model->project,
                 model->name, model->shape_count, model->material_count, by_option, by_map, by_values, model->bone_count, model->has_bound, model->reason[0] ? ", not read: " : "",
                 model->reason);
            for (uint32_t i = 0; i < model->material_count; i++) {
                const MkwVkMapMaterial& m = model->materials[i];
                logf("vk: map editor: report: material %s blend=%s option=%d map=%u(%s) values=%d", m.name, blend_name(m.blend), m.emission_option, m.emission_map_count,
                     m.emission_map_count ? m.emission_maps[0].texture : "-", m.by_values);
            }
            for (uint32_t i = 0; i < model->bone_count; i++) logf("vk: map editor: report: bone %u %s", i, model->bones[i].name);
        }
    }
}

}  // namespace mkwvk::editor::lights
