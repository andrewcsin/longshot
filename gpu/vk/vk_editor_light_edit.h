// The map editor's changes to lights, emissive materials and the ambient, as pure functions on the scene's file content
// (map_editor_file.h): an edit of a shipped light makes an override that holds only what differs from the game's value; an edit back to
// the game's value takes the field out of it, and an override left with nothing is removed. The lights the user made are changed
// directly. tests/test_editor_light_logic.cpp checks it. No Vulkan, no ImGui.
#pragma once

#include <algorithm>
#include <string>
#include <vector>

#include "vk_editor_light_logic.h"
#include "vk_editor_light_scale.h"

namespace mkwvk::editor_lights {

enum class Field { kPosition, kDirection, kColor, kIntensity, kRange, kRadius, kInner, kOuter, kExtent, kRoll, kEnabled, kLabel,
                         // for ray tracing only (map_editor_file.h: RtLight)
                         kRtSize, kRtStrength, kRtShadows, kRtSpread, kRtMode, kRtTilt, kRtSide, kRtReach };

struct FieldInfo {
    const char* name;
    int count;   // numbers it takes (0: a switch or a text)
};
inline FieldInfo field_info(Field f) {
    static const FieldInfo t[] = {{"position", 3}, {"direction", 3}, {"color", 3}, {"intensity", 1}, {"range", 1}, {"radius", 1},
                                  {"inner", 1}, {"outer", 1}, {"extent", 2}, {"roll", 1}, {"enabled", 0}, {"label", 0}, {"rt-size", 1}, {"rt-strength", 1}, {"rt-shadows", 0}, {"rt-spread", 1}, {"rt-mode", 0}, {"rt-tilt", 2}, {"rt-side", 0}, {"rt-reach", 1}};
    return t[(int)f];
}
inline bool field_from(const std::string& s, Field* out) {
    for (int i = 0; i <= (int)Field::kRtReach; i++)
        if (s == field_info((Field)i).name) return *out = (Field)i, true;
    return false;
}

struct EditValue {
    float f[3] = {0, 0, 0};
    bool on = true;
    std::string text;
};

inline bool is_rt_field(Field f) { return f >= Field::kRtSize; }

namespace detail {
inline float held(float v, float lo, float hi) { return std::min(hi, std::max(lo, v)); }
}  // namespace detail

/// One ray tracing field set on an RtLight (numbers held to their ranges). false: a mode or a side that is not one
inline bool apply_rt(me::RtLight* r, Field f, const EditValue& v) {
    switch (f) {
    case Field::kRtSize: r->size = detail::held(v.f[0], 0.0f, 1e6f); return true;
    case Field::kRtStrength: r->strength = detail::held(v.f[0], 0.0f, 1e9f); return true;
    case Field::kRtShadows: r->shadows = v.on; return true;
    case Field::kRtSpread: r->beam.spread = detail::held(v.f[0], 0.0f, me::kMaxSpread); return true;
    case Field::kRtMode: return me::emit_mode_from(v.text, &r->beam.mode);
    case Field::kRtTilt:
        for (int i = 0; i < 2; i++) r->beam.tilt[i] = detail::held(v.f[i], -me::kMaxTilt, me::kMaxTilt);
        return true;
    case Field::kRtSide: return me::emit_side_from(v.text, &r->beam.side);
    case Field::kRtReach: r->beam.reach = detail::held(v.f[0], 0.0f, 1e9f); return true;
    default: return false;
    }
}

enum class EditResult { kOk, kNotApplicable, kNoSuchLight };

namespace detail {

template <size_t N>
inline void set_or_clear(std::optional<std::array<float, N>>* slot, const float* now, const float* game) {
    bool same = true;
    for (size_t i = 0; i < N; i++) same = same && now[i] == game[i];
    if (same) return slot->reset();
    std::array<float, N> a;
    std::copy(now, now + N, a.begin());
    *slot = a;
}
inline void set_or_clear(std::optional<float>* slot, float now, float game) {
    if (now == game) slot->reset();
    else *slot = now;
}

}  // namespace detail

/// Changes one field of a light of the merged list. A user's light is changed in the file's content; a shipped one gets (or loses) a
/// field of its override; `enabled` of a shipped light is the override's "disabled". Returns kNotApplicable for a field the light has no
/// use for (a label or a roll of a shipped light)
inline EditResult edit_field(me::SceneEdits* edits, const ResolvedLight& target, const std::vector<GameLight>& game, Field field, const EditValue& v) {
    if (target.user) {
        if (target.user_index < 0 || (size_t)target.user_index >= edits->lights.size()) return EditResult::kNoSuchLight;
        me::UserLight& u = edits->lights[(size_t)target.user_index];
        switch (field) {
        case Field::kPosition: std::copy(v.f, v.f + 3, u.position); break;
        case Field::kDirection: std::copy(v.f, v.f + 3, u.direction); break;
        case Field::kColor: std::copy(v.f, v.f + 3, u.color); break;
        case Field::kIntensity: u.intensity = v.f[0]; break;
        case Field::kRange: u.range = v.f[0]; break;
        case Field::kRadius: u.radius = v.f[0]; break;
        case Field::kInner: u.inner = v.f[0]; break;
        case Field::kOuter: u.outer = v.f[0]; break;
        case Field::kExtent: std::copy(v.f, v.f + 2, u.extent); break;
        case Field::kRoll: u.roll = v.f[0]; break;
        case Field::kEnabled: u.enabled = v.on; break;
        case Field::kLabel: u.label = v.text; break;
        default:
            if (!apply_rt(&u.rt, field, v)) return EditResult::kNotApplicable;
            break;
        }
        return EditResult::kOk;
    }
    if (target.game_index < 0 || (size_t)target.game_index >= game.size()) return EditResult::kNoSuchLight;
    if (field == Field::kRoll || field == Field::kLabel) return EditResult::kNotApplicable;
    const GameLight& g = game[(size_t)target.game_index];
    me::Override* o = edits->find_override(g.key);
    me::Override fresh;
    if (!o) fresh.key = g.key;
    me::Override& ov = o ? *o : fresh;
    switch (field) {
    case Field::kPosition: detail::set_or_clear(&ov.position, v.f, g.v.position); break;
    case Field::kDirection: detail::set_or_clear(&ov.direction, v.f, g.v.direction); break;
    case Field::kColor: detail::set_or_clear(&ov.color, v.f, g.v.color); break;
    case Field::kIntensity: detail::set_or_clear(&ov.intensity, v.f[0], g.v.intensity); break;
    case Field::kRange: detail::set_or_clear(&ov.range, v.f[0], g.v.range); break;
    case Field::kRadius: detail::set_or_clear(&ov.radius, v.f[0], g.v.radius); break;
    case Field::kInner: detail::set_or_clear(&ov.inner, v.f[0], g.v.inner); break;
    case Field::kOuter: detail::set_or_clear(&ov.outer, v.f[0], g.v.outer); break;
    case Field::kExtent: detail::set_or_clear(&ov.extent, v.f, g.v.extent); break;
    case Field::kEnabled: ov.disabled = !v.on; break;
    default:
        if (is_rt_field(field)) {
            me::RtLight r = ov.rt.value_or(me::RtLight{});
            if (!apply_rt(&r, field, v)) return EditResult::kNotApplicable;
            if (r.is_default()) ov.rt.reset();
            else ov.rt = r;
        }
        break;
    }
    if (o) {
        if (o->changes_nothing()) edits->overrides.erase(edits->overrides.begin() + (o - edits->overrides.data()));
    } else if (!fresh.changes_nothing()) {
        edits->overrides.push_back(std::move(fresh));
    }
    return EditResult::kOk;
}

/// One field of an emissive mark's ray tracing values (blur, rt-spread, rt-tilt, rt-mode, rt-side, rt-reach, condition): numbers in f, a name or the
/// condition's text in `text`. Numbers are held to their ranges. false: not a field of it, or a name that is not one
inline bool set_emissive_field(me::Emissive* e, const std::string& field, const float f[2], const std::string& text) {
    if (field == "blur") return e->blur = detail::held(f[0], 0.0f, 1.0f), true;
    if (field == "condition") return e->condition = text, true;
    me::RtLight r;
    r.beam = e->beam;
    Field id;
    if (!field_from(field, &id) || !is_rt_field(id) || id == Field::kRtSize || id == Field::kRtStrength || id == Field::kRtShadows) return false;
    EditValue v;
    v.f[0] = f[0], v.f[1] = f[1], v.text = text;
    if (!apply_rt(&r, id, v)) return false;
    return e->beam = r.beam, true;
}

/// "Reset": the shipped light's override removed. true: there was one
inline bool reset_override(me::SceneEdits* edits, const me::LightKey& key) {
    for (size_t i = 0; i < edits->overrides.size(); i++)
        if (edits->overrides[i].key.identity() == key.identity()) return edits->overrides.erase(edits->overrides.begin() + (std::ptrdiff_t)i), true;
    return false;
}

/// "Add a light here": a user's light fixed to an object. Without a bone it sits at the centre of the model's bound (in the object's
/// frame); with one, at the bone's origin. The new light's id. A world light (obj NULL and object 0) is put at `at`
inline std::string add_user_light(me::SceneEdits* edits, me::LightKind kind, uint64_t object, const std::string& bone, const ObjectInfo* obj, const float at[3], float exposure = 0.0f) {
    me::UserLight l;
    l.id = edits->next_id(), l.kind = kind;
    // a new light is SEEN where it is put: about 8 m of reach at the present exposure (the range the game derives from the intensity), a 0.2 m source, a warm white
    l.intensity = editor_light_scale::default_intensity(exposure), l.radius = editor_light_scale::kDefaultRadius;
    std::copy(editor_light_scale::kWarmWhite, editor_light_scale::kWarmWhite + 3, l.color);
    if (object) {
        l.anchor.world = false, l.anchor.object = object, l.anchor.bone = bone;
        if (bone.empty() && obj && obj->has_bound)
            for (int k = 0; k < 3; k++) l.position[k] = (obj->bound_min[k] + obj->bound_max[k]) * 0.5f;
    } else if (at) {
        std::copy(at, at + 3, l.position);
    }
    if (kind == me::LightKind::kSpot) l.outer = 40, l.inner = 20;
    edits->lights.push_back(l);
    return l.id;
}

inline std::string duplicate_user_light(me::SceneEdits* edits, const std::string& id) {
    const me::UserLight* src = edits->find_light(id);
    if (!src) return "";
    me::UserLight copy = *src;
    copy.id = edits->next_id();
    copy.label = copy.label.empty() ? "copy" : copy.label + " copy";
    edits->lights.push_back(copy);
    return copy.id;
}

inline bool delete_user_light(me::SceneEdits* edits, const std::string& id) {
    for (size_t i = 0; i < edits->lights.size(); i++)
        if (edits->lights[i].id == id) return edits->lights.erase(edits->lights.begin() + (std::ptrdiff_t)i), true;
    return false;
}

/// An emissive entry made or changed (one for the object when object is not 0, else for the actor). true: it was made
inline bool set_emissive(me::SceneEdits* edits, uint64_t object, const std::string& actor, const std::string& material, bool enabled, float strength,
                         const std::optional<std::array<float, 3>>& color, const std::string& texture, const std::string& piece = std::string(), const std::string& shape = std::string()) {
    me::Emissive* e = edits->find_emissive(object, object ? std::string() : actor, material, piece, shape);
    const bool made = !e;
    if (made) {
        edits->emissive.emplace_back();
        e = &edits->emissive.back();
        e->object = object, e->actor = object ? std::string() : actor, e->material = material, e->piece = piece, e->shape = shape;
    }
    e->enabled = enabled, e->strength = strength, e->color = color, e->texture = texture;
    return made;
}

inline bool remove_emissive(me::SceneEdits* edits, uint64_t object, const std::string& actor, const std::string& material, const std::string& piece = std::string(), const std::string& shape = std::string()) {
    for (size_t i = 0; i < edits->emissive.size(); i++) {
        const me::Emissive& e = edits->emissive[i];
        if (e.object == object && e.actor == (object ? std::string() : actor) && e.material == material && e.piece == piece && e.shape == shape)
            return edits->emissive.erase(edits->emissive.begin() + (std::ptrdiff_t)i), true;
    }
    return false;
}

}  // namespace mkwvk::editor_lights
