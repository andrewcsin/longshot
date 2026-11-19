// The map editor's per-scene file, format version 2: the tags of map_editor.h and, with them, the lights the user made, the changes to
// the lights the game ships, the emissive materials and the scene's ambient. No Vulkan, ImGui or file access; tests/test_map_editor_file.cpp
// checks it with invented data.
//
// It is read as map_editor.h's reader reads a tag file: strict about what it understands (types, the identifiers' forms, a key twice,
// the format version: a newer one is refused, saying so), tolerant of what it does not (unknown fields at any level are ignored). A
// version 1 file (tags only) is read as a version 2 file with no lights, overrides, emissive entries or ambient; the next write is
// version 2. The writer is deterministic: the same content always gives the same bytes (entries are ordered by their identity, the
// numbers are the shortest text that reads back as the same float), and reading a file and writing it again gives it again.
// A target that is not in the scene any more (an object, a light, a material) is kept in the file and reported by the merge
// (vk_editor_light_logic.h), never dropped.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "map_editor.h"

namespace mkwvk::map_editor {

constexpr int kSceneFormat = 2;

enum class LightKind { kPoint, kSpot, kRectangle };

inline const char* light_kind_name(LightKind k) { return k == LightKind::kPoint ? "point" : k == LightKind::kSpot ? "spot" : "rectangle"; }
inline bool light_kind_from(std::string_view s, LightKind* out) {
    if (s == "point") return *out = LightKind::kPoint, true;
    if (s == "spot") return *out = LightKind::kSpot, true;
    if (s == "rectangle") return *out = LightKind::kRectangle, true;
    return false;
}

/// Where a user light is fixed: the world, or a placed object (its hash) with an optional bone of the object's model
struct Anchor {
    bool world = true;
    uint64_t object = 0;
    std::string bone;
    bool operator==(const Anchor& o) const { return world == o.world && object == o.object && bone == o.bone; }
};

// ---- the values for the later ray tracing and path tracing renderers: DATA ONLY. Nothing of the game's renderer reads them, and no code may route
// one into a material parameter or the game's own light fields (an emissive mark's strength is the light the surface casts, never its own glow) ----

/// Where a beam of a rectangle light or an emissive mark points: the surface's normal, the normal tilted by two angles in the surface's frame, or the
/// scene's sun direction at the time
enum class EmitMode { kNormal, kTilted, kSun };
inline const char* emit_mode_name(EmitMode m) { return m == EmitMode::kNormal ? "normal" : m == EmitMode::kTilted ? "tilted" : "sun"; }
inline bool emit_mode_from(std::string_view s, EmitMode* out) {
    if (s == "normal") return *out = EmitMode::kNormal, true;
    if (s == "tilted") return *out = EmitMode::kTilted, true;
    if (s == "sun") return *out = EmitMode::kSun, true;
    return false;
}
enum class EmitSide { kFront, kBack, kBoth };
inline const char* emit_side_name(EmitSide m) { return m == EmitSide::kFront ? "front" : m == EmitSide::kBack ? "back" : "both"; }
inline bool emit_side_from(std::string_view s, EmitSide* out) {
    if (s == "front") return *out = EmitSide::kFront, true;
    if (s == "back") return *out = EmitSide::kBack, true;
    if (s == "both") return *out = EmitSide::kBoth, true;
    return false;
}

// the defaults and the ranges, one named constant each
constexpr float kDefaultSpread = 90.0f;     // degrees: all directions
constexpr float kMaxSpread = 90.0f;
constexpr float kMaxTilt = 90.0f;           // degrees, either way, of each of the two angles
constexpr float kDefaultBlur = 1.0f;        // one averaged colour

/// How an emitting surface sends its light: the same for a rectangle light and an emissive mark
struct Beam {
    float spread = kDefaultSpread;   // degrees, 0 to 90: 0 a straight beam along the direction, 90 all directions
    EmitMode mode = EmitMode::kNormal;
    float tilt[2] = {0, 0};          // tilted: degrees toward the surface's u axis and toward its v axis, against the normal
    EmitSide side = EmitSide::kFront;
    float reach = 0;                 // metres; 0 the physical falloff
    bool is_default() const { return *this == Beam{}; }
    bool operator==(const Beam& o) const {
        return spread == o.spread && mode == o.mode && tilt[0] == o.tilt[0] && tilt[1] == o.tilt[1] && side == o.side && reach == o.reach;
    }
};

/// What a light carries for ray tracing: how scattered it is (a point's or a spot's source size; a rectangle's beam), a factor on its intensity,
/// and whether it casts shadows. Separate from the game's own `radius`, which the normal renderer uses
struct RtLight {
    float size = 0;         // metres: a point's sphere radius, a spot's disc radius; 0 a sharp point
    float strength = 1;     // a factor on the intensity, for ray tracing only
    bool shadows = true;
    Beam beam;              // a rectangle's
    bool is_default() const { return *this == RtLight{}; }
    bool operator==(const RtLight& o) const { return size == o.size && strength == o.strength && shadows == o.shadows && beam == o.beam; }
};

/// A light the user made. position and direction are in the anchor's frame: the world's, or the object's (its transform applied), or the
/// bone's (the object's transform times the bone's rest pose)
struct UserLight {
    std::string id;   // ours: "u1", "u2" ...
    LightKind kind = LightKind::kPoint;
    Anchor anchor;
    float position[3] = {0, 0, 0};
    float direction[3] = {0, -1, 0};   // a spot's axis, a rectangle's normal
    float color[3] = {1, 1, 1};
    float intensity = 1;
    float range = 10;     // point, spot: how far it reaches
    float radius = 0.1f;  // the source's radius
    float inner = 20, outer = 40;   // a spot's cone angles in degrees
    float extent[2] = {1, 1};       // a rectangle's size along its two axes (as the baked list's: half or whole by the calibration)
    float roll = 0;                 // a rectangle's turn about its normal, degrees
    bool enabled = true;
    std::string label;
    std::string condition;   // free text for later: the state this light is on in
    RtLight rt;              // for ray tracing only
};

/// The identity of a light the game ships: a placed light by its group and key; a rig light by its key, bone and slot; a baked light
/// by its kind and index and a checksum of its position (so that a changed list is noticed: an override whose checksum differs is not
/// applied, and is reported)
struct LightKey {
    enum Source { kPlaced, kRig, kBaked } source = kPlaced;
    std::string group, key, bone;
    int slot = 0;
    std::string baked_kind;   // "point", "spot" or "rectangle"
    uint32_t index = 0;
    uint32_t checksum = 0;
    /// The text two keys are the same by (for a baked light the checksum is not part of it: it is compared on its own)
    std::string identity() const {
        switch (source) {
        case kPlaced: return "placed|" + group + "|" + key;
        case kRig: return "rig|" + key + "|" + bone + "|" + std::to_string(slot);
        default: return "baked|" + baked_kind + "|" + std::to_string(index);
        }
    }
};

/// What the user changed of a shipped light: only these fields (set), and whether it is off
struct Override {
    LightKey key;
    bool disabled = false;
    std::optional<std::array<float, 3>> position, direction, color;
    std::optional<float> intensity, range, radius, inner, outer;
    std::optional<std::array<float, 2>> extent;
    std::optional<RtLight> rt;   // set only when it differs from the defaults
    bool changes_nothing() const {
        return !disabled && !position && !direction && !color && !intensity && !range && !radius && !inner && !outer && !extent && !rt;
    }
};

/// A material made emissive (or not) by the user: for one placed object (its hash) or every object of an actor
struct Emissive {
    uint64_t object = 0;   // a placed object's hash; 0 for an actor's
    std::string actor;     // when object is 0
    std::string material;
    bool enabled = true;
    float strength = 1;
    std::optional<std::array<float, 3>> color;
    std::string texture;   // which texture gives the light's pattern: "" the material's own emission map
    std::string shape;     // the name of one shape of the object's model (a sub-object's part in one material), "" for the material on the whole object; with `piece`, one piece of that shape
    std::string piece;     // the stable name of one connected piece of the material's mesh ("x,y,z:n": the centre in millimetres in the model's space and the triangle count); "" the whole material
    float blur = kDefaultBlur;   // 0 the texture's pattern projected as it is, 1 one averaged colour
    Beam beam;
    std::string condition;       // free text for later, as on lights
    std::string target() const { return object ? "object:" + detail::hash_text(object) : "actor:" + actor; }
};

enum class AmbientMode { kPalette, kFixed, kSkyAverage };
inline const char* ambient_mode_name(AmbientMode m) { return m == AmbientMode::kPalette ? "palette" : m == AmbientMode::kFixed ? "fixed" : "sky_average"; }
inline bool ambient_mode_from(std::string_view s, AmbientMode* out) {
    if (s == "palette") return *out = AmbientMode::kPalette, true;
    if (s == "fixed") return *out = AmbientMode::kFixed, true;
    if (s == "sky_average") return *out = AmbientMode::kSkyAverage, true;
    return false;
}

struct Ambient {
    AmbientMode mode = AmbientMode::kPalette;   // the game's palette, a fixed colour, or the sky's average
    // what the game can take: a hemisphere, a colour from above, a colour from below and one intensity (a fixed colour is both the same)
    float top[3] = {0.2f, 0.2f, 0.2f};
    float bottom[3] = {0.2f, 0.2f, 0.2f};
    float intensity = 1;
    bool operator==(const Ambient& o) const {
        for (int i = 0; i < 3; i++)
            if (top[i] != o.top[i] || bottom[i] != o.bottom[i]) return false;
        return mode == o.mode && intensity == o.intensity;
    }
};

/// Everything of the file but the tags and the scene's record
struct SceneEdits {
    std::vector<UserLight> lights;
    std::vector<Override> overrides;
    std::vector<Emissive> emissive;
    std::vector<std::string> notes;   // what the reader changed to fit (a number out of range, clamped): shown, never an error
    Ambient ambient;

    UserLight* find_light(const std::string& id) {
        for (UserLight& l : lights)
            if (l.id == id) return &l;
        return nullptr;
    }
    const UserLight* find_light(const std::string& id) const { return const_cast<SceneEdits*>(this)->find_light(id); }
    /// The next free id: "u" and one more than the largest number after a "u" in an id
    std::string next_id() const {
        uint64_t top = 0;
        for (const UserLight& l : lights) {
            if (l.id.size() < 2 || l.id[0] != 'u') continue;
            uint64_t n = 0;
            bool digits = l.id.size() < 12;
            for (size_t i = 1; i < l.id.size() && digits; i++) {
                digits = l.id[i] >= '0' && l.id[i] <= '9';
                n = n * 10 + (uint64_t)(l.id[i] - '0');
            }
            if (digits && n > top) top = n;
        }
        return "u" + std::to_string(top + 1);
    }
    Override* find_override(const LightKey& k) {
        for (Override& o : overrides)
            if (o.key.identity() == k.identity()) return &o;
        return nullptr;
    }
    const Override* find_override(const LightKey& k) const { return const_cast<SceneEdits*>(this)->find_override(k); }
    /// The mark of an object (or an actor: its kind) and a material, at the scope `piece` names ("" the whole material, else one piece of it)
    Emissive* find_emissive(uint64_t object, const std::string& actor, const std::string& material, const std::string& piece = std::string(), const std::string& shape = std::string()) {
        for (Emissive& e : emissive)
            if (e.object == object && e.actor == actor && e.material == material && e.piece == piece && e.shape == shape) return &e;
        return nullptr;
    }
    bool empty() const { return lights.empty() && overrides.empty() && emissive.empty() && ambient == Ambient{}; }
};

namespace detail {

inline bool want_number(const Value& v, float* out, const char* what, Problem* p) {
    if (v.type != Value::kNumber) return p->offset = v.offset, p->message = std::string(what) + " must be a number", false;
    *out = std::strtof(v.text.c_str(), nullptr);
    if (!std::isfinite(*out)) return p->offset = v.offset, p->message = "a number out of range", false;
    return true;
}
inline bool want_floats(const Value& v, float* out, size_t n, const char* what, Problem* p) {
    if (v.type != Value::kArray || v.items.size() != n)
        return p->offset = v.offset, p->message = std::string(what) + " is an array of " + std::to_string(n) + " numbers", false;
    for (size_t k = 0; k < n; k++)
        if (!want_number(v.items[k], &out[k], what, p)) return false;
    return true;
}
inline bool want_bool(const Value* v, bool* out, const char* what, Problem* p) {
    if (!v) return true;
    if (v->type != Value::kBool) return p->offset = v->offset, p->message = std::string(what) + " must be true or false", false;
    return *out = v->boolean, true;
}
/// An optional number (or a number array of n) into a std::optional
inline bool opt_number(const Value* v, std::optional<float>* out, const char* what, Problem* p) {
    if (!v) return true;
    float f;
    if (!want_number(*v, &f, what, p)) return false;
    return *out = f, true;
}
template <size_t N>
inline bool opt_floats(const Value* v, std::optional<std::array<float, N>>* out, const char* what, Problem* p) {
    if (!v) return true;
    std::array<float, N> a{};
    if (!want_floats(*v, a.data(), N, what, p)) return false;
    return *out = a, true;
}
/// The shortest plain text of f that reads back as f: a decimal where one does (20, 0.25, 1500), an exponent only for what is very large or
/// small; a non-finite value and -0 are 0
inline std::string number_text(float f) {
    if (!std::isfinite(f) || f == 0.0f) return "0";
    char buf[48];
    const float mag = std::fabs(f);
    if (mag >= 1e-4f && mag < 1e9f)
        for (int decimals = 0; decimals <= 12; decimals++) {
            std::snprintf(buf, sizeof buf, "%.*f", decimals, (double)f);
            if (std::strtof(buf, nullptr) == f) return buf;
        }
    return float_text(f);
}
inline bool read_checksum(const Value& v, uint32_t* out, Problem* p) {
    if (v.type != Value::kString || v.text.size() != 8) return p->offset = v.offset, p->message = "a checksum is 8 hexadecimal digits in a string", false;
    uint32_t h = 0;
    for (char c : v.text) {
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return p->offset = v.offset, p->message = "a checksum is 8 hexadecimal digits in a string", false;
        h = h << 4 | (uint32_t)d;
    }
    return *out = h, true;
}
inline std::string checksum_text(uint32_t h) {
    char buf[12];
    std::snprintf(buf, sizeof buf, "%08x", (unsigned)h);
    return buf;
}

/// An optional number held to [lo, hi]: a value outside is clamped and said in `notes` (never an error); not a number is an error
inline bool read_clamped(const Value* v, float* out, float lo, float hi, const std::string& who, const char* name, std::vector<std::string>* notes, Problem* p) {
    if (!v) return true;
    float f;
    if (!want_number(*v, &f, name, p)) return false;
    const float c = std::min(hi, std::max(lo, f));
    if (c != f) notes->push_back(who + ": " + name + " " + number_text(f) + " is out of range, taken as " + number_text(c));
    return *out = c, true;
}

/// The beam members (spread, direction {mode, tilt}, side, reach) of an object: a light's `rt` or an emissive entry
inline bool read_beam(const Value& v, Beam* b, const std::string& who, std::vector<std::string>* notes, Problem* p) {
    if (!read_clamped(v.member("spread"), &b->spread, 0.0f, kMaxSpread, who, "spread", notes, p)) return false;
    if (!read_clamped(v.member("reach"), &b->reach, 0.0f, 1e9f, who, "reach", notes, p)) return false;
    if (const Value* d = v.member("direction")) {
        if (d->type != Value::kObject) return p->offset = d->offset, p->message = "direction is an object with a mode and a tilt", false;
        if (const Value* m = d->member("mode"); m && (m->type != Value::kString || !emit_mode_from(m->text, &b->mode)))
            return p->offset = m->offset, p->message = "direction.mode is normal, tilted or sun", false;
        if (const Value* t = d->member("tilt")) {
            float a[2];
            if (!want_floats(*t, a, 2, "direction.tilt", p)) return false;
            for (int i = 0; i < 2; i++) {
                b->tilt[i] = std::min(kMaxTilt, std::max(-kMaxTilt, a[i]));
                if (b->tilt[i] != a[i]) notes->push_back(who + ": tilt " + number_text(a[i]) + " is out of range, taken as " + number_text(b->tilt[i]));
            }
        }
    }
    if (const Value* sd = v.member("side"); sd && (sd->type != Value::kString || !emit_side_from(sd->text, &b->side)))
        return p->offset = sd->offset, p->message = "side is front, back or both", false;
    return true;
}

inline bool read_rt(const Value& v, RtLight* r, const std::string& who, std::vector<std::string>* notes, Problem* p) {
    if (v.type != Value::kObject) return p->offset = v.offset, p->message = "rt is an object", false;
    if (!read_clamped(v.member("size"), &r->size, 0.0f, 1e6f, who, "size", notes, p) || !read_clamped(v.member("strength"), &r->strength, 0.0f, 1e9f, who, "strength", notes, p)) return false;
    return want_bool(v.member("shadows"), &r->shadows, "shadows", p) && read_beam(v, &r->beam, who, notes, p);
}

inline bool read_user_light(const Value& v, UserLight* l, std::vector<std::string>* notes, Problem* p) {
    if (v.type != Value::kObject) return p->offset = v.offset, p->message = "a light is an object", false;
    const Value* id = v.member("id");
    if (!id || id->type != Value::kString || id->text.empty()) return p->offset = id ? id->offset : v.offset, p->message = "a light has an id, a string", false;
    l->id = id->text;
    const Value* kind = v.member("kind");
    if (!kind || kind->type != Value::kString || !light_kind_from(kind->text, &l->kind))
        return p->offset = kind ? kind->offset : v.offset, p->message = "a light's kind is point, spot or rectangle", false;
    if (!want_string(v.member("label"), &l->label, "label", p) || !want_string(v.member("condition"), &l->condition, "condition", p)) return false;
    if (!want_bool(v.member("enabled"), &l->enabled, "enabled", p)) return false;
    if (const Value* f = v.member("fixed")) {
        if (f->type != Value::kObject) return p->offset = f->offset, p->message = "fixed is an object", false;
        const Value* to = f->member("to");
        if (!to || to->type != Value::kString || (to->text != "world" && to->text != "object"))
            return p->offset = to ? to->offset : f->offset, p->message = "fixed.to is world or object", false;
        l->anchor.world = to->text == "world";
        if (!l->anchor.world) {
            const Value* h = f->member("hash");
            if (!h) return p->offset = f->offset, p->message = "a light fixed to an object has its hash", false;
            if (!read_hash(*h, &l->anchor.object, p)) return false;
            if (!l->anchor.object) return p->offset = h->offset, p->message = "a hash of 0 is no object", false;
            if (!want_string(f->member("bone"), &l->anchor.bone, "bone", p)) return false;
        }
    }
    const struct { const char* key; float* out; size_t n; } arrays[] = {
        {"position", l->position, 3}, {"direction", l->direction, 3}, {"color", l->color, 3}, {"extent", l->extent, 2}};
    for (const auto& a : arrays)
        if (const Value* m = v.member(a.key); m && !want_floats(*m, a.out, a.n, a.key, p)) return false;
    const struct { const char* key; float* out; } numbers[] = {{"intensity", &l->intensity}, {"range", &l->range}, {"radius", &l->radius},
                                                                {"inner", &l->inner}, {"outer", &l->outer}, {"roll", &l->roll}};
    for (const auto& n : numbers)
        if (const Value* m = v.member(n.key); m && !want_number(*m, n.out, n.key, p)) return false;
    if (const Value* r = v.member("rt"); r && !read_rt(*r, &l->rt, "light " + l->id, notes, p)) return false;
    return true;
}

inline bool read_override(const Value& v, Override* o, std::vector<std::string>* notes, Problem* p) {
    if (v.type != Value::kObject) return p->offset = v.offset, p->message = "an override is an object", false;
    const Value* src = v.member("source");
    if (!src || src->type != Value::kString) return p->offset = src ? src->offset : v.offset, p->message = "an override's source is placed, rig or baked", false;
    LightKey& k = o->key;
    if (src->text == "placed") {
        k.source = LightKey::kPlaced;
        if (!want_string(v.member("group"), &k.group, "group", p) || !want_string(v.member("key"), &k.key, "key", p)) return false;
        if (!v.member("key")) return p->offset = v.offset, p->message = "a placed light's override has its key", false;
    } else if (src->text == "rig") {
        k.source = LightKey::kRig;
        if (!want_string(v.member("key"), &k.key, "key", p) || !want_string(v.member("bone"), &k.bone, "bone", p)) return false;
        if (!v.member("key")) return p->offset = v.offset, p->message = "a rig light's override has its key", false;
        float slot = 0;
        if (const Value* s = v.member("slot"); s && (!want_number(*s, &slot, "slot", p) || slot < 0 || slot > 2 || slot != std::floor(slot)))
            return p->offset = s->offset, p->message = "a slot is 0, 1 or 2", false;
        k.slot = (int)slot;
    } else if (src->text == "baked") {
        k.source = LightKey::kBaked;
        const Value* kind = v.member("kind");
        if (!kind || kind->type != Value::kString || (kind->text != "point" && kind->text != "spot" && kind->text != "rectangle"))
            return p->offset = kind ? kind->offset : v.offset, p->message = "a baked light's kind is point, spot or rectangle", false;
        k.baked_kind = kind->text;
        const Value* idx = v.member("index");
        float fi = 0;
        if (!idx || !want_number(*idx, &fi, "index", p) || fi < 0 || fi != std::floor(fi) || fi > 1e9f)
            return p->offset = idx ? idx->offset : v.offset, p->message = "an index is a whole number", false;
        k.index = (uint32_t)fi;
        if (const Value* c = v.member("checksum"); c && !read_checksum(*c, &k.checksum, p)) return false;
    } else {
        return p->offset = src->offset, p->message = "an override's source is placed, rig or baked", false;
    }
    if (!want_bool(v.member("disabled"), &o->disabled, "disabled", p)) return false;
    if (const Value* set = v.member("set")) {
        if (set->type != Value::kObject) return p->offset = set->offset, p->message = "set is an object", false;
        if (!opt_floats(set->member("position"), &o->position, "position", p) || !opt_floats(set->member("direction"), &o->direction, "direction", p) ||
            !opt_floats(set->member("color"), &o->color, "color", p) || !opt_floats(set->member("extent"), &o->extent, "extent", p) ||
            !opt_number(set->member("intensity"), &o->intensity, "intensity", p) || !opt_number(set->member("range"), &o->range, "range", p) ||
            !opt_number(set->member("radius"), &o->radius, "radius", p) || !opt_number(set->member("inner"), &o->inner, "inner", p) ||
            !opt_number(set->member("outer"), &o->outer, "outer", p))
            return false;
    }
    if (const Value* r = v.member("rt")) {
        RtLight rt;
        if (!read_rt(*r, &rt, "override of " + o->key.identity(), notes, p)) return false;
        if (!rt.is_default()) o->rt = rt;
    }
    return true;
}

inline bool read_emissive(const Value& v, Emissive* e, std::vector<std::string>* notes, Problem* p) {
    if (v.type != Value::kObject) return p->offset = v.offset, p->message = "an emissive entry is an object", false;
    const Value* obj = v.member("object");
    const Value* actor = v.member("actor");
    if (!obj == !actor) return p->offset = v.offset, p->message = "an emissive entry has an object or an actor, one of them", false;
    if (obj && !read_hash(*obj, &e->object, p)) return false;
    if (obj && !e->object) return p->offset = obj->offset, p->message = "a hash of 0 is no object", false;
    if (actor && !want_string(actor, &e->actor, "actor", p)) return false;
    if (actor && e->actor.empty()) return p->offset = actor->offset, p->message = "an actor's name is not empty", false;
    const Value* mat = v.member("material");
    if (!mat || mat->type != Value::kString || mat->text.empty()) return p->offset = mat ? mat->offset : v.offset, p->message = "an emissive entry has a material, a string", false;
    e->material = mat->text;
    if (!want_bool(v.member("enabled"), &e->enabled, "enabled", p) || !want_string(v.member("texture"), &e->texture, "texture", p) || !want_string(v.member("piece"), &e->piece, "piece", p) || !want_string(v.member("shape"), &e->shape, "shape", p)) return false;
    if (const Value* s = v.member("strength"); s && !want_number(*s, &e->strength, "strength", p)) return false;
    const std::string who = "emissive " + e->target() + " / " + e->material;
    if (!read_clamped(v.member("blur"), &e->blur, 0.0f, 1.0f, who, "blur", notes, p) || !read_beam(v, &e->beam, who, notes, p) ||
        !want_string(v.member("condition"), &e->condition, "condition", p))
        return false;
    return opt_floats(v.member("color"), &e->color, "color", p);
}

inline bool read_ambient(const Value& v, Ambient* a, Problem* p) {
    if (v.type != Value::kObject) return p->offset = v.offset, p->message = "ambient is an object", false;
    if (const Value* m = v.member("mode"); m && (m->type != Value::kString || !ambient_mode_from(m->text, &a->mode)))
        return p->offset = m->offset, p->message = "the ambient's mode is palette, fixed or sky_average", false;
    // (a file with the one `color` reads as both: it was the ambient's colour before the hemisphere; top and bottom, when given, win)
    if (const Value* c = v.member("color")) {
        if (!want_floats(*c, a->top, 3, "color", p)) return false;
        std::copy(a->top, a->top + 3, a->bottom);
    }
    if (const Value* t = v.member("top"); t && !want_floats(*t, a->top, 3, "top", p)) return false;
    if (const Value* b = v.member("bottom"); b && !want_floats(*b, a->bottom, 3, "bottom", p)) return false;
    if (const Value* i = v.member("intensity"); i && !want_number(*i, &a->intensity, "intensity", p)) return false;
    return true;
}

/// A document of format 1 or 2: the tags as the version 1 reader reads them, and the rest from format 2
inline bool read_scene_document(const Value& root, TagSet* tags, SceneEdits* edits, Problem* p) {
    if (root.type != Value::kObject) return p->offset = root.offset, p->message = "the document is an object", false;
    const Value* f = root.member("format");
    if (!f) return p->offset = root.offset, p->message = "no format version", false;
    if (f->type != Value::kNumber || f->text.find_first_of(".eE-") != std::string::npos || f->text.size() > 9 || f->text == "0")
        return p->offset = f->offset, p->message = "the format version is a positive whole number", false;
    const int version = std::atoi(f->text.c_str());
    if (version > kSceneFormat)
        return p->offset = f->offset,
               p->message = "format version " + f->text + " is newer than this program's " + std::to_string(kSceneFormat) + ": it was saved by a newer version",
               false;
    // (the tags, the scene and the record are version 1's: its reader reads them, with its own checks)
    Value as_v1 = root;
    for (size_t i = 0; i < as_v1.keys.size(); i++)
        if (as_v1.keys[i] == "format") as_v1.items[i].text = "1";
    if (!read_document(as_v1, tags, p)) return false;
    SceneEdits e;
    if (version >= 2) {
        if (const Value* ls = root.member("lights")) {
            if (ls->type != Value::kArray) return p->offset = ls->offset, p->message = "lights is an array", false;
            for (const Value& lv : ls->items) {
                UserLight l;
                if (!read_user_light(lv, &l, &e.notes, p)) return false;
                if (e.find_light(l.id)) return p->offset = lv.offset, p->message = "a light id twice", false;
                e.lights.push_back(std::move(l));
            }
        }
        if (const Value* os = root.member("overrides")) {
            if (os->type != Value::kArray) return p->offset = os->offset, p->message = "overrides is an array", false;
            for (const Value& ov : os->items) {
                Override o;
                if (!read_override(ov, &o, &e.notes, p)) return false;
                if (e.find_override(o.key)) return p->offset = ov.offset, p->message = "an override twice for one light", false;
                e.overrides.push_back(std::move(o));
            }
        }
        if (const Value* es = root.member("emissive")) {
            if (es->type != Value::kArray) return p->offset = es->offset, p->message = "emissive is an array", false;
            for (const Value& ev : es->items) {
                Emissive m;
                if (!read_emissive(ev, &m, &e.notes, p)) return false;
                if (e.find_emissive(m.object, m.actor, m.material, m.piece, m.shape)) return p->offset = ev.offset, p->message = "an emissive entry twice for one material", false;
                e.emissive.push_back(std::move(m));
            }
        }
        if (const Value* am = root.member("ambient"); am && !read_ambient(*am, &e.ambient, p)) return false;
    }
    *edits = std::move(e);
    return true;
}

inline void put_floats(std::string& out, const float* v, size_t n) {
    out += '[';
    for (size_t i = 0; i < n; i++) out += (i ? ", " : "") + number_text(v[i]);
    out += ']';
}

/// A natural order for ids: "u2" before "u10"
inline bool id_before(const std::string& a, const std::string& b) { return a.size() != b.size() ? a.size() < b.size() : a < b; }

/// The members of a beam that differ from the defaults, each as `"name": value`
inline void beam_fields(const Beam& b, std::vector<std::string>* f) {
    const Beam d;
    if (b.spread != d.spread) f->push_back("\"spread\": " + number_text(b.spread));
    if (b.mode != d.mode || b.tilt[0] != d.tilt[0] || b.tilt[1] != d.tilt[1]) {
        std::string t;
        put_floats(t, b.tilt, 2);
        f->push_back(std::string("\"direction\": {\"mode\": \"") + emit_mode_name(b.mode) + "\", \"tilt\": " + t + "}");
    }
    if (b.side != d.side) f->push_back(std::string("\"side\": \"") + emit_side_name(b.side) + "\"");
    if (b.reach != d.reach) f->push_back("\"reach\": " + number_text(b.reach));
}

/// `,\n<indent>"rt": {...}` for a block that is not all defaults, else nothing (an old file stays as it was written)
inline void write_rt(std::string& out, const RtLight& r, const char* indent) {
    if (r.is_default()) return;
    const RtLight d;
    std::vector<std::string> f;
    if (r.size != d.size) f.push_back("\"size\": " + number_text(r.size));
    if (r.strength != d.strength) f.push_back("\"strength\": " + number_text(r.strength));
    if (r.shadows != d.shadows) f.push_back(std::string("\"shadows\": ") + (r.shadows ? "true" : "false"));
    beam_fields(r.beam, &f);
    out += std::string(",\n") + indent + "\"rt\": {";
    for (size_t i = 0; i < f.size(); i++) out += std::string(i ? ",\n" : "\n") + indent + "  " + f[i];
    out += std::string("\n") + indent + "}";
}

inline void write_user_light(std::string& out, const UserLight& l) {
    out += "    {\n      \"id\": ", write_string(out, l.id);
    out += std::string(",\n      \"kind\": \"") + light_kind_name(l.kind) + "\",\n      \"label\": ", write_string(out, l.label);
    out += std::string(",\n      \"enabled\": ") + (l.enabled ? "true" : "false");
    out += ",\n      \"fixed\": ";
    if (l.anchor.world) out += "{\"to\": \"world\"}";
    else {
        out += "{\"to\": \"object\", \"hash\": \"" + hash_text(l.anchor.object) + "\", \"bone\": ", write_string(out, l.anchor.bone), out += "}";
    }
    out += ",\n      \"position\": ", put_floats(out, l.position, 3);
    out += ",\n      \"direction\": ", put_floats(out, l.direction, 3);
    out += ",\n      \"color\": ", put_floats(out, l.color, 3);
    out += ",\n      \"intensity\": " + number_text(l.intensity);
    if (l.kind != LightKind::kPoint) out += ",\n      \"range\": " + number_text(l.range);   // (a point has no range of its own: the game derives it from the intensity; the reader still accepts the key)
    out += ",\n      \"radius\": " + number_text(l.radius) + ",\n      \"inner\": " + number_text(l.inner) + ",\n      \"outer\": " + number_text(l.outer);
    out += ",\n      \"extent\": ", put_floats(out, l.extent, 2);
    out += ",\n      \"roll\": " + number_text(l.roll) + ",\n      \"condition\": ", write_string(out, l.condition);
    write_rt(out, l.rt, "      ");
    out += "\n    }";
}

inline void write_override(std::string& out, const Override& o) {
    const LightKey& k = o.key;
    out += "    {\n      \"source\": ";
    if (k.source == LightKey::kPlaced) out += "\"placed\",\n      \"group\": ", write_string(out, k.group), out += ",\n      \"key\": ", write_string(out, k.key);
    else if (k.source == LightKey::kRig)
        out += "\"rig\",\n      \"key\": ", write_string(out, k.key), out += ",\n      \"bone\": ", write_string(out, k.bone), out += ",\n      \"slot\": " + std::to_string(k.slot);
    else {
        out += "\"baked\",\n      \"kind\": ", write_string(out, k.baked_kind), out += ",\n      \"index\": " + std::to_string(k.index);
        out += ",\n      \"checksum\": \"" + checksum_text(k.checksum) + "\"";
    }
    out += std::string(",\n      \"disabled\": ") + (o.disabled ? "true" : "false") + ",\n      \"set\": {";
    std::string set;
    const auto field = [&](const char* name, const std::string& text) { set += (set.empty() ? "\n        \"" : ",\n        \"") + std::string(name) + "\": " + text; };
    const auto arr = [](const float* v, size_t n) { std::string t; return put_floats(t, v, n), t; };
    if (o.position) field("position", arr(o.position->data(), 3));
    if (o.direction) field("direction", arr(o.direction->data(), 3));
    if (o.color) field("color", arr(o.color->data(), 3));
    if (o.intensity) field("intensity", number_text(*o.intensity));
    if (o.range) field("range", number_text(*o.range));
    if (o.radius) field("radius", number_text(*o.radius));
    if (o.inner) field("inner", number_text(*o.inner));
    if (o.outer) field("outer", number_text(*o.outer));
    if (o.extent) field("extent", arr(o.extent->data(), 2));
    out += set.empty() ? "}" : set + "\n      }";
    if (o.rt) write_rt(out, *o.rt, "      ");
    out += "\n    }";
}

inline void write_emissive(std::string& out, const Emissive& e) {
    out += "    {\n      ";
    if (e.object) out += "\"object\": \"" + hash_text(e.object) + "\"";
    else out += "\"actor\": ", write_string(out, e.actor);
    out += ",\n      \"material\": ", write_string(out, e.material);
    out += std::string(",\n      \"enabled\": ") + (e.enabled ? "true" : "false") + ",\n      \"strength\": " + number_text(e.strength);
    if (e.color) out += ",\n      \"color\": ", put_floats(out, e.color->data(), 3);
    out += ",\n      \"texture\": ", write_string(out, e.texture);
    if (!e.shape.empty()) out += ",\n      \"shape\": ", write_string(out, e.shape);   // (only when set)
    if (!e.piece.empty()) out += ",\n      \"piece\": ", write_string(out, e.piece);   // (only when set: a file without pieces is written as before)
    std::vector<std::string> f;
    if (e.blur != kDefaultBlur) f.push_back("\"blur\": " + number_text(e.blur));
    beam_fields(e.beam, &f);
    for (const std::string& x : f) out += ",\n      " + x;
    if (!e.condition.empty()) out += ",\n      \"condition\": ", write_string(out, e.condition);
    out += "\n    }";
}

template <class T, class Write>
inline void write_array(std::string& out, const std::vector<const T*>& items, Write write) {
    if (items.empty()) return void(out += "[]");
    out += "[\n";
    for (size_t i = 0; i < items.size(); i++) {
        write(out, *items[i]);
        out += i + 1 == items.size() ? "\n" : ",\n";
    }
    out += "  ]";
}

}  // namespace detail

/// The text of a scene's file: format version 2, 2-space indent, LF, a newline at the end. Same content, same bytes
inline std::string write_scene(const TagSet& set, const SceneEdits& edits) {
    using namespace detail;
    // (the tags section exactly as version 1 writes it: its writer's text, cut to the pieces after the version)
    std::string v1 = write_tags(set);
    std::string head = "{\n  \"format\": " + std::to_string(kSceneFormat) + v1.substr(v1.find(",\n  \"scene\""));
    head.resize(head.size() - 3);   // ("\n}\n" ends it)
    std::string out = head;
    std::vector<const UserLight*> lights;
    for (const UserLight& l : edits.lights) lights.push_back(&l);
    std::stable_sort(lights.begin(), lights.end(), [](const UserLight* a, const UserLight* b) { return id_before(a->id, b->id); });
    out += ",\n  \"lights\": ", write_array(out, lights, write_user_light);
    std::vector<const Override*> overrides;
    for (const Override& o : edits.overrides) overrides.push_back(&o);
    std::stable_sort(overrides.begin(), overrides.end(), [](const Override* a, const Override* b) { return a->key.identity() < b->key.identity(); });
    out += ",\n  \"overrides\": ", write_array(out, overrides, write_override);
    std::vector<const Emissive*> emissive;
    for (const Emissive& e : edits.emissive) emissive.push_back(&e);
    std::stable_sort(emissive.begin(), emissive.end(), [](const Emissive* a, const Emissive* b) {
        return std::make_tuple(a->target(), a->material, a->shape, a->piece) < std::make_tuple(b->target(), b->material, b->shape, b->piece);
    });
    out += ",\n  \"emissive\": ", write_array(out, emissive, write_emissive);
    out += std::string(",\n  \"ambient\": {\n    \"mode\": \"") + ambient_mode_name(edits.ambient.mode) + "\",\n    \"top\": ";
    put_floats(out, edits.ambient.top, 3);
    out += ",\n    \"bottom\": ";
    put_floats(out, edits.ambient.bottom, 3);
    out += ",\n    \"intensity\": " + number_text(edits.ambient.intensity) + "\n  }\n}\n";
    return out;
}

/// Reads a scene file of format 1 or 2. false: *err says why and where; the outputs are left as they were. Any bytes are safe.
inline bool read_scene(std::string_view text, TagSet* tags, SceneEdits* edits, LoadError* err) {
    detail::Parser parser(text);
    detail::Value root;
    if (!parser.document(&root)) return *err = parser.error(), false;
    detail::Problem p;
    TagSet t;
    SceneEdits e;
    if (!detail::read_scene_document(root, &t, &e, &p)) return *err = parser.finish(p.offset, p.message), false;
    return *tags = std::move(t), *edits = std::move(e), true;
}

}  // namespace mkwvk::map_editor
