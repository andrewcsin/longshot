// The map editor's light list, as pure functions (vk_editor_lights.cpp shows it; tests/test_editor_light_logic.cpp checks it with invented
// data): the lights the game ships (from the host's snapshot, flattened by vk_editor_snapshot.h), the user's changes to them and the
// lights the user made (map_editor_file.h), merged into the one list the editor shows and a later renderer will consume; each light with
// its world position and orientation resolved (the placed object's transform, the bone's rest pose, the offset), its source named and
// its "changed by the user" state. No Vulkan, no ImGui.
//
// ORDER. A shipped light's values are the game's; the user's override for it (matched by the light's identity) replaces the fields it
// holds and may turn the light off; then the position is resolved. Lights the user made follow, in the order of their ids. A light, an
// object or a material the file names that the scene does not have is kept, and the report says so: nothing is dropped.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "vk_editor_rt_geom.h"

#include "map_editor_file.h"
#include "vk_editor_geom.h"
#include "vk_editor_logic.h"

namespace mkwvk::editor_lights {

namespace me = map_editor;
namespace eg = editor_geom;

enum class Source { kPlaced, kRig, kBakedPoint, kBakedSpot, kBakedRect, kUser };
constexpr int kSources = 6;
enum class Kind { kPoint, kSpot, kRect, kAmplifier };

inline const char* source_title(Source s) {
    static const char* const t[kSources] = {"Placed lights", "Lights on objects", "Baked points", "Baked spots", "Baked rectangles", "Your lights"};
    return t[(int)s];
}
/// The word a scripted action names a source by
inline const char* source_token(Source s) {
    static const char* const t[kSources] = {"placed", "object", "baked-point", "baked-spot", "baked-rect", "user"};
    return t[(int)s];
}
inline bool source_from_token(const std::string& s, Source* out) {
    for (int i = 0; i < kSources; i++)
        if (s == source_token((Source)i)) return *out = (Source)i, true;
    return false;
}
inline const char* kind_name(Kind k) { return k == Kind::kPoint ? "point" : k == Kind::kSpot ? "spot" : k == Kind::kRect ? "rectangle" : "amplifier"; }

/// A light's editable values in its own frame: the world's for placed and baked lights, the object's or its bone's for the others
struct Values {
    float position[3] = {0, 0, 0};
    float direction[3] = {0, -1, 0};
    float color[3] = {1, 1, 1};
    float intensity = 1, range = 0, radius = 0, inner = 0, outer = 0;
    float extent[2] = {0, 0};
    float temperature = 0;   // Kelvin, for a light of the game that takes its colour from one (the colour above is what it gives); 0 when it has none
};

/// A light the game ships, as the snapshot gives it
struct GameLight {
    Source source = Source::kPlaced;
    Kind kind = Kind::kPoint;
    me::LightKey key;
    std::string name;               // as the lists name it
    uint32_t object_index = ~0u;    // a rig light: the placed object it hangs on
    uint64_t object = 0;
    eg::Pose pose;                  // that object's placement
    bool has_bone_pose = false;
    float bone_world[12] = {0};
    std::string bone;               // the bone it names
    bool has_direction = false;
    bool has_axes = false;          // a baked rectangle: its two axes, in the world
    float axis_u[3] = {1, 0, 0}, axis_v[3] = {0, 0, 1};
    bool found = true;              // a placed or rig light: its setting file was read
    Values v;                       // in its frame
    std::string note;
};

/// What the merge needs of a placed object: its placement, its model's bound, and its bones' rest poses
struct ObjectInfo {
    eg::Pose pose;
    std::string actor;
    bool has_bound = false;
    float bound_min[3] = {0, 0, 0}, bound_max[3] = {0, 0, 0};
    std::vector<eg::ModelBox> shapes;       // the boxes of the model's shapes in the model's space (one that has a box each)
    std::vector<std::string> shape_names;
    std::vector<int> shape_index;               // the model's shape number of each of those shapes (shapes without a box are left out above)
    std::string model_project, model_name;      // the model, for the mesh reader (host/map_editor_surface.c)
    std::vector<std::string> shape_materials;   // the material each of those shapes uses (the name the file gives)
    int object_class = 4;                       // MODEL_OBJ_* (host/oot_model_class.h; 4: no model)
    std::vector<uint8_t> shape_class, shape_emissive;   // the material class (MODEL_MAT_*) of each of those shapes, and whether its material glows
    std::vector<std::string> shape_nodes;       // the sub-object the shape's name says ("" none)
    std::vector<uint8_t> shape_generic;         // its node name is the modelling tool's own default
    bool has_model_shapes() const { return !shapes.empty(); }
    std::function<const float*(const std::string& bone)> bone;   // a bone's 3x4 rest pose, or NULL
};
using ObjectLookup = std::function<const ObjectInfo*(uint64_t hash)>;

/// A light of the merged list
struct ResolvedLight {
    Source source = Source::kPlaced;
    Kind kind = Kind::kPoint;
    size_t source_index = 0;   // its place among the lights of its source
    int game_index = -1;       // into the game's lights, or -1 for a user's
    int user_index = -1;       // into the edits' lights, or -1
    std::string id;            // identity: the override's key, or the user's id
    std::string name;          // for the lists
    me::LightKey key;
    uint64_t object = 0;       // the object it is on, 0 for none
    std::string frame;         // "world", "object <actor>", "bone <name> of <actor>"
    bool placed = true;        // its position could be resolved (an object that is gone leaves it at the origin of its frame: not drawn)
    Values local;              // in the frame, the user's changes applied
    // the world:
    float position[3] = {0, 0, 0};
    float direction[3] = {0, -1, 0};   // a spot's axis; a rectangle's normal
    float axis_u[3] = {1, 0, 0}, axis_v[3] = {0, 0, 1};
    float half_extent[2] = {0, 0};     // a rectangle's from its centre to its edge along each axis
    bool enabled = true;
    bool changed = false;      // the user changed it (an override, or a light of their own)
    bool user = false;
    bool disabled_by_user = false;
    bool stale = false;        // a baked light whose list changed since the override was made: the override is not applied
    std::string label, condition;
    me::RtLight rt;            // for ray tracing only: the user's light's, or the override's over the defaults
};

struct MergeReport {
    std::vector<std::string> missing;   // what the file names and the scene does not have
    std::vector<std::string> stale;     // overrides of baked lights whose checksum no longer matches
};

struct MergeInput {
    const std::vector<GameLight>* game = nullptr;
    const me::SceneEdits* edits = nullptr;
    eg::RotationConv rot;
    eg::RectConv rect;
    ObjectLookup objects;   // a placed object by hash; NULL pointer for none
    std::function<bool(const me::Emissive&)> emissive_exists;   // whether an emissive entry's target and material are in the scene
};

/// FNV-1a over the bytes of a baked light's three position floats, the checksum an override of it holds
inline uint32_t baked_checksum(const float position[3]) {
    uint32_t h = 2166136261u;
    for (int k = 0; k < 3; k++) {
        uint32_t bits;
        std::memcpy(&bits, &position[k], 4);
        for (int b = 0; b < 4; b++) h = (h ^ ((bits >> (8 * b)) & 0xFF)) * 16777619u;
    }
    return h;
}

inline void apply_override(const me::Override& o, Values* v) {
    if (o.position) std::copy(o.position->begin(), o.position->end(), v->position);
    if (o.direction) std::copy(o.direction->begin(), o.direction->end(), v->direction);
    if (o.color) std::copy(o.color->begin(), o.color->end(), v->color);
    if (o.extent) std::copy(o.extent->begin(), o.extent->end(), v->extent);
    if (o.intensity) v->intensity = *o.intensity;
    if (o.range) v->range = *o.range;
    if (o.radius) v->radius = *o.radius;
    if (o.inner) v->inner = *o.inner;
    if (o.outer) v->outer = *o.outer;
}

inline Kind kind_of(me::LightKind k) { return k == me::LightKind::kPoint ? Kind::kPoint : k == me::LightKind::kSpot ? Kind::kSpot : Kind::kRect; }

namespace detail {

/// The values of a light in its frame, put in the world by the frame's object, bone and offset
struct Frame {
    bool world = true;
    bool ok = true;
    const ObjectInfo* object = nullptr;
    eg::Pose pose;
    const float* bone = nullptr;
};

inline void put(float* dst, eg::V v) { dst[0] = v.x, dst[1] = v.y, dst[2] = v.z; }

/// A direction given in the frame, in the world (unit)
inline eg::V direction_of(const Frame& f, const MergeInput& in, eg::V d) {
    return f.world ? eg::normalized(d, {0, -1, 0}) : eg::place_direction(f.pose, in.rot, f.bone, d);
}

inline void resolve(const Frame& f, const MergeInput& in, ResolvedLight* r) {
    const Values& l = r->local;
    put(r->direction, direction_of(f, in, eg::from(l.direction)));
    if (f.world) return std::copy(l.position, l.position + 3, r->position), void();
    r->placed = f.ok;
    put(r->position, eg::place_point(f.pose, in.rot, f.bone, eg::from(l.position)));
}

}  // namespace detail

/// The merged list: the game's lights with their overrides applied (in the order the game gave them), then the user's (by id). Each has
/// its world values; the report lists what the file names that is not in the scene
inline std::vector<ResolvedLight> merge(const MergeInput& in, MergeReport* report) {
    std::vector<ResolvedLight> out;
    MergeReport rep;
    const std::vector<GameLight> none;
    const std::vector<GameLight>& game = in.game ? *in.game : none;
    std::set<std::string> matched;
    size_t per_source[kSources] = {0, 0, 0, 0, 0, 0};
    for (size_t gi = 0; gi < game.size(); gi++) {
        const GameLight& g = game[gi];
        ResolvedLight r;
        r.source = g.source, r.kind = g.kind, r.game_index = (int)gi, r.key = g.key, r.id = g.key.identity(), r.name = g.name;
        r.source_index = per_source[(int)g.source]++;
        r.local = g.v, r.object = g.object;
        const me::Override* ov = in.edits ? in.edits->find_override(g.key) : nullptr;
        if (ov) {
            matched.insert(ov->key.identity());
            if (g.key.source == me::LightKey::kBaked && ov->key.checksum != g.key.checksum) {
                r.stale = true;
                rep.stale.push_back(r.id + ": the baked list changed since the override was made (checksum " + me::detail::checksum_text(ov->key.checksum) +
                                    ", now " + me::detail::checksum_text(g.key.checksum) + ")");
            } else {
                apply_override(*ov, &r.local);
                r.changed = !ov->changes_nothing();
                if (ov->rt) r.rt = *ov->rt;
                r.disabled_by_user = ov->disabled;
            }
        }
        r.enabled = !r.disabled_by_user;
        // (the frame: the world's for placed and baked lights; a rig light's object, and the bone's rest pose)
        detail::Frame f;
        if (g.source == Source::kRig) {
            f.world = false, f.pose = g.pose, f.bone = g.has_bone_pose ? g.bone_world : nullptr;
            r.frame = g.has_bone_pose ? "bone " + g.bone + " of object" : "object";
        } else {
            r.frame = "world";
        }
        detail::resolve(f, in, &r);
        if (g.has_axes) {
            std::copy(g.axis_u, g.axis_u + 3, r.axis_u), std::copy(g.axis_v, g.axis_v + 3, r.axis_v);
            detail::put(r.direction, eg::rect_normal(eg::from(r.axis_u), eg::from(r.axis_v), in.rect));
            if (std::memcmp(r.local.direction, g.v.direction, sizeof g.v.direction) != 0) {
                // (a direction the user gave: the axes follow it, and it is the normal as given)
                eg::V u, v;
                eg::rect_axes_from_normal(eg::from(r.local.direction), 0.0f, &u, &v);
                detail::put(r.axis_u, u), detail::put(r.axis_v, v);
                detail::put(r.direction, eg::normalized(eg::from(r.local.direction), {0, -1, 0}));
            }
        }
        const float k = g.kind == Kind::kRect && in.rect.whole_extent ? 0.5f : 1.0f;
        r.half_extent[0] = r.local.extent[0] * k, r.half_extent[1] = r.local.extent[1] * k;
        out.push_back(std::move(r));
    }
    if (in.edits) {
        for (const me::Override& o : in.edits->overrides)
            if (!matched.count(o.key.identity())) rep.missing.push_back("override of " + o.key.identity() + ": no such light in the scene");
        std::vector<size_t> user_order;   // (the user's lights in the order of their ids: the same whatever the file's order)
        for (size_t ui = 0; ui < in.edits->lights.size(); ui++) user_order.push_back(ui);
        std::stable_sort(user_order.begin(), user_order.end(), [&](size_t a, size_t b) { return me::detail::id_before(in.edits->lights[a].id, in.edits->lights[b].id); });
        for (const size_t ui : user_order) {
            const me::UserLight& u = in.edits->lights[ui];
            ResolvedLight r;
            r.source = Source::kUser, r.kind = kind_of(u.kind), r.user = true, r.changed = true, r.user_index = (int)ui, r.id = u.id;
            r.name = u.label.empty() ? u.id : u.id + " " + u.label;
            r.label = u.label, r.condition = u.condition, r.enabled = u.enabled, r.rt = u.rt;
            r.source_index = per_source[(int)Source::kUser]++;
            std::copy(u.position, u.position + 3, r.local.position), std::copy(u.direction, u.direction + 3, r.local.direction);
            std::copy(u.color, u.color + 3, r.local.color);
            r.local.intensity = u.intensity, r.local.range = u.range, r.local.radius = u.radius, r.local.inner = u.inner, r.local.outer = u.outer;
            std::copy(u.extent, u.extent + 2, r.local.extent);
            detail::Frame f;
            if (!u.anchor.world) {
                const ObjectInfo* obj = in.objects ? in.objects(u.anchor.object) : nullptr;
                r.object = u.anchor.object;
                f.world = false, f.object = obj, f.ok = obj != nullptr;
                if (obj) {
                    f.pose = obj->pose;
                    f.bone = !u.anchor.bone.empty() && obj->bone ? obj->bone(u.anchor.bone) : nullptr;
                    if (!u.anchor.bone.empty() && !f.bone) rep.missing.push_back("light " + u.id + ": no bone " + u.anchor.bone + " on object " + me::detail::hash_text(u.anchor.object));
                    r.frame = (f.bone ? "bone " + u.anchor.bone + " of " : "object ") + obj->actor;
                } else {
                    rep.missing.push_back("light " + u.id + ": object " + me::detail::hash_text(u.anchor.object) + " is not in the scene");
                    r.frame = "object " + me::detail::hash_text(u.anchor.object) + " (not in the scene)";
                }
            } else {
                r.frame = "world";
            }
            detail::resolve(f, in, &r);
            r.half_extent[0] = u.extent[0], r.half_extent[1] = u.extent[1];
            if (u.kind == me::LightKind::kRectangle) {
                // (a rectangle's axes from its normal and roll, in the frame; turned into the world like a direction)
                eg::V a, b;
                eg::rect_axes_from_normal(eg::from(r.local.direction), u.roll, &a, &b);
                detail::put(r.axis_u, detail::direction_of(f, in, a)), detail::put(r.axis_v, detail::direction_of(f, in, b));
            }
            out.push_back(std::move(r));
        }
        if (in.emissive_exists)
            for (const me::Emissive& e : in.edits->emissive)
                if (!in.emissive_exists(e)) rep.missing.push_back("emissive " + e.target() + " / " + e.material + ": not in the scene");
    }
    if (report) *report = std::move(rep);
    return out;
}


// ============================ what is listed and drawn ============================

constexpr size_t kMaxLightMarkers = 800;
constexpr size_t kMaxLightRows = 400;

struct LightMarker {
    uint32_t index = 0;   // into the merged list
    float x = 0, y = 0;   // the window pixel of its position
    float distance = 0;   // from the camera
};

struct LightMarkerCounts {
    uint32_t in_range[kSources] = {0, 0, 0, 0, 0, 0};   // of the kinds switched on, within the marker distance (and placed)
    uint32_t drawn[kSources] = {0, 0, 0, 0, 0, 0};      // inside the picture and among the nearest kMaxLightMarkers
};

/// The lights that get a marker: of a kind switched on, placed, within max_distance of the eye and inside the picture, nearest first, at
/// most `cap`. A disabled light has one too (it is drawn dimmed)
inline std::vector<LightMarker> select_light_markers(const std::vector<ResolvedLight>& lights, const bool kinds_on[kSources],
                                                     const me::Mat4& view_proj, const me::Vec3& eye, float max_distance,
                                                     const me::DepthConvention& conv, const PresentRect& rect, size_t cap,
                                                     LightMarkerCounts* counts) {
    std::vector<LightMarker> out;
    LightMarkerCounts n;
    for (size_t i = 0; i < lights.size(); i++) {
        const ResolvedLight& l = lights[i];
        if (!kinds_on[(int)l.source] || !l.placed) continue;
        const float d = editor_logic::distance_between(eye, l.position);
        if (!(d <= max_distance)) continue;
        n.in_range[(int)l.source]++;
        const me::ProjectResult r = me::project(view_proj, {l.position[0], l.position[1], l.position[2]}, conv, rect);
        if (r.status == me::ProjectStatus::kOk) out.push_back({(uint32_t)i, r.x, r.y, d});
    }
    const auto nearer = [](const LightMarker& a, const LightMarker& b) { return a.distance < b.distance || (a.distance == b.distance && a.index < b.index); };
    if (out.size() > cap) {
        std::nth_element(out.begin(), out.begin() + (std::ptrdiff_t)cap, out.end(), nearer);
        out.resize(cap);
    }
    std::sort(out.begin(), out.end(), nearer);
    for (const LightMarker& m : out) n.drawn[(int)lights[m.index].source]++;
    if (counts) *counts = n;
    return out;
}

/// Which marker a click takes: the nearest in the picture's pixels within the radius, of two within a hair the nearer to the camera
inline int pick_light_marker(const std::vector<LightMarker>& markers, float x, float y, float radius) {
    int best = -1;
    float best_d = 0;
    for (size_t i = 0; i < markers.size(); i++) {
        const float dx = markers[i].x - x, dy = markers[i].y - y;
        const float d = std::sqrt(dx * dx + dy * dy);
        if (!(d <= radius)) continue;
        if (best < 0 || d < best_d - editor_logic::kTieSlack || (std::fabs(d - best_d) <= editor_logic::kTieSlack && markers[i].distance < markers[(size_t)best].distance))
            best = (int)i, best_d = d;
    }
    return best;
}

struct ListedLight {
    uint32_t index = 0;   // into the merged list
    float distance = -1;  // from the camera, -1 when there is none
};

/// The rows of one source's list: the lights whose name (or label) holds the filter, nearest first when the camera is known, else in the
/// source's order; at most `cap`
inline std::vector<ListedLight> list_lights(const std::vector<ResolvedLight>& lights, Source source, std::string_view filter, const me::Vec3* eye,
                                            size_t cap) {
    std::vector<ListedLight> out;
    for (size_t i = 0; i < lights.size(); i++) {
        const ResolvedLight& l = lights[i];
        if (l.source != source || !editor_logic::filter_match(l.name, filter)) continue;
        out.push_back({(uint32_t)i, eye && l.placed ? editor_logic::distance_between(*eye, l.position) : -1.0f});
    }
    const auto before = [&](const ListedLight& a, const ListedLight& b) {
        if (eye && a.distance != b.distance) return a.distance < b.distance;
        return lights[a.index].source_index < lights[b.index].source_index;
    };
    if (out.size() > cap) {
        std::nth_element(out.begin(), out.begin() + (std::ptrdiff_t)cap, out.end(), before);
        out.resize(cap);
    }
    std::sort(out.begin(), out.end(), before);
    return out;
}

/// The lights of each source
inline std::array<size_t, kSources> count_by_source(const std::vector<ResolvedLight>& lights) {
    std::array<size_t, kSources> n{};
    for (const ResolvedLight& l : lights) n[(size_t)l.source]++;
    return n;
}

/// The light whose name or id has `what` (a whole number: the place among its source's lights), of a source
inline int find_light(const std::vector<ResolvedLight>& lights, Source source, const std::string& what) {
    const bool number = !what.empty() && what.find_first_not_of("0123456789") == std::string::npos && what.size() < 9;
    const size_t index = number ? (size_t)std::stoul(what) : 0;
    for (size_t i = 0; i < lights.size(); i++) {
        const ResolvedLight& l = lights[i];
        if (l.source != source) continue;
        if (number ? l.source_index == index : (l.id == what || editor_logic::filter_match(l.name, what))) return (int)i;
    }
    return -1;
}

/// A rectangle of the picture the editor's own windows cover; a marker or a label under one is not drawn
struct ScreenRect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
inline bool covered(const std::vector<ScreenRect>& rects, float x, float y) {
    for (const ScreenRect& r : rects)
        if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) return true;
    return false;
}

/// The labels of a frame, nearest first: one that would overlap a label already placed is left out (its dot stays). `force` places a label
/// whatever is under it (the selected one) and still counts it
struct LabelPlacer {
    std::vector<ScreenRect> placed;
    void reset() { placed.clear(); }
    bool place(float x, float y, float w, float h, bool force = false) {
        const ScreenRect r{x, y, x + w, y + h};
        if (!force)
            for (const ScreenRect& p : placed)
                if (r.x0 < p.x1 && p.x0 < r.x1 && r.y0 < p.y1 && p.y0 < r.y1) return false;
        placed.push_back(r);
        return true;
    }
};

/// The emitting face of an object's emissive material: of the shapes that use the material, the one whose largest face is the largest, in the world
/// (the shape's box under the object's placement, eg::emit_face's guess: see vk_editor_rt_geom.h). `shape` is its name. false: no shape of the
/// object uses the material, or the model gave no box for it
inline bool emissive_face(const ObjectInfo& o, const std::string& material, const eg::RotationConv& rot, eg::EmitFace* face, std::string* shape) {
    bool found = false;
    float best = -1;
    for (size_t i = 0; i < o.shapes.size() && i < o.shape_materials.size(); i++) {
        if (o.shape_materials[i] != material) continue;
        const eg::EmitFace f = eg::emit_face(eg::model_box_to_world(o.pose, rot, o.shapes[i]));
        const float area = f.hu * f.hv;
        if (!(area > best)) continue;
        best = area, *face = f, found = true;
        if (shape) *shape = i < o.shape_names.size() ? o.shape_names[i] : std::string();
    }
    return found;
}

}  // namespace mkwvk::editor_lights
