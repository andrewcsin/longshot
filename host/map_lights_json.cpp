// (longshot) host/map_lights_json.h: the map editor's per-scene file, read with the editor's own reader (gpu/vk/map_editor_file.h: header
// only, pure) and copied into plain structs for the host's C code. The only C++ file of the host's executable: nx2/build.py compiles it
// with the Vulkan back end's flags and links the executable as C++ when it is there.
#include "map_lights_json.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../gpu/vk/map_editor_file.h"

namespace {

using namespace mkwvk::map_editor;

bool copy_text(char* to, size_t cap, const std::string& from, const char* what, std::string* why) {
    if (from.size() >= cap) {
        *why = std::string("a ") + what + " is longer than the feed takes (" + std::to_string(cap - 1) + " bytes)";
        return false;
    }
    std::memcpy(to, from.c_str(), from.size() + 1);
    return true;
}

void copy3(float* to, const float* from) { std::memcpy(to, from, 3 * sizeof(float)); }

bool convert(const SceneEdits& e, MlSceneEdits* out, std::string* why) {
    std::memset(out, 0, sizeof *out);
    out->lights = static_cast<MlLight*>(std::calloc(e.lights.size() + 1, sizeof(MlLight)));
    out->overrides = static_cast<MlOverride*>(std::calloc(e.overrides.size() + 1, sizeof(MlOverride)));
    out->emissive = static_cast<MlEmissive*>(std::calloc(e.emissive.size() + 1, sizeof(MlEmissive)));
    if (!out->lights || !out->overrides || !out->emissive) return *why = "out of memory", false;
    for (const UserLight& l : e.lights) {
        MlLight& m = out->lights[out->nlights];
        if (!copy_text(m.id, sizeof m.id, l.id, "light id", why) || !copy_text(m.bone, sizeof m.bone, l.anchor.bone, "bone name", why)) return false;
        m.kind = l.kind == LightKind::kPoint ? ML_KIND_POINT : l.kind == LightKind::kSpot ? ML_KIND_SPOT : ML_KIND_RECT;
        m.enabled = l.enabled, m.world = l.anchor.world, m.object = l.anchor.world ? 0 : l.anchor.object;
        copy3(m.position, l.position), copy3(m.direction, l.direction), copy3(m.color, l.color);
        m.intensity = l.intensity, m.range = l.range, m.radius = l.radius, m.inner = l.inner, m.outer = l.outer;
        out->nlights++;
    }
    for (const Override& o : e.overrides) {
        MlOverride& m = out->overrides[out->noverrides];
        const LightKey& k = o.key;
        if (!copy_text(m.group, sizeof m.group, k.group, "group name", why) || !copy_text(m.key, sizeof m.key, k.key, "light key", why) ||
            !copy_text(m.bone, sizeof m.bone, k.bone, "bone name", why))
            return false;
        m.source = k.source == LightKey::kPlaced ? ML_SRC_PLACED : k.source == LightKey::kRig ? ML_SRC_RIG : ML_SRC_BAKED;
        m.slot = k.slot, m.disabled = o.disabled;
        if (o.position) m.set |= ML_SET_POSITION, copy3(m.position, o.position->data());
        if (o.direction) m.set |= ML_SET_DIRECTION, copy3(m.direction, o.direction->data());
        if (o.color) m.set |= ML_SET_COLOR, copy3(m.color, o.color->data());
        if (o.intensity) m.set |= ML_SET_INTENSITY, m.intensity = *o.intensity;
        if (o.range) m.set |= ML_SET_RANGE, m.range = *o.range;
        if (o.radius) m.set |= ML_SET_RADIUS, m.radius = *o.radius;
        if (o.inner) m.set |= ML_SET_INNER, m.inner = *o.inner;
        if (o.outer) m.set |= ML_SET_OUTER, m.outer = *o.outer;
        out->noverrides++;
    }
    for (const Emissive& m : e.emissive) {
        MlEmissive& o = out->emissive[out->nemissive];
        if (!copy_text(o.material, sizeof o.material, m.material, "material name", why) || !copy_text(o.actor, sizeof o.actor, m.actor, "actor name", why)) return false;
        o.object = m.object, o.enabled = m.enabled, o.strength = m.strength;
        out->nemissive++;
    }
    out->ambient.mode = e.ambient.mode == AmbientMode::kFixed ? ML_AMBIENT_FIXED : e.ambient.mode == AmbientMode::kSkyAverage ? ML_AMBIENT_SKY : ML_AMBIENT_PALETTE;
    // (the hemisphere's two colours; the ray tracing values of lights and emissive marks are not read here: nothing in the game takes them)
    copy3(out->ambient.top, e.ambient.top);
    copy3(out->ambient.bottom, e.ambient.bottom);
    out->ambient.intensity = e.ambient.intensity;
    return true;
}

void put_why(char* why, size_t cap, const std::string& text) {
    if (!why || !cap) return;
    std::snprintf(why, cap, "%s", text.c_str());
}

}  // namespace

extern "C" int ml_json_parse(const char* text, size_t n, MlSceneEdits* out, char* why, size_t why_cap) {
    std::memset(out, 0, sizeof *out);
    try {
        TagSet tags;
        SceneEdits edits;
        LoadError err;
        if (!read_scene(std::string_view(text, n), &tags, &edits, &err)) return put_why(why, why_cap, err.text()), 0;
        std::string problem;
        if (!convert(edits, out, &problem)) {
            ml_json_free(out);
            return put_why(why, why_cap, problem), 0;
        }
        return 1;
    } catch (...) {   // (out of memory inside the reader)
        ml_json_free(out);
        return put_why(why, why_cap, "out of memory"), 0;
    }
}

extern "C" void ml_json_free(MlSceneEdits* e) {
    if (!e) return;
    std::free(e->lights);
    std::free(e->overrides);
    std::free(e->emissive);
    std::memset(e, 0, sizeof *e);
}
