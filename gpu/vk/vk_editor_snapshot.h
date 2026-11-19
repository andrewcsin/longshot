// The map editor's view of the host's snapshot (MkwVkMapSnapshot, version 38): the shipped lights flattened into the pure logic's
// GameLight list, and the placed objects with their models' bounds and bones as ObjectInfo, for the merge (vk_editor_light_logic.h).
// tests/test_editor_light_logic.cpp builds a snapshot by hand and runs these. No Vulkan, no ImGui.
#pragma once

#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "vk_api.h"
#include "vk_editor_light_logic.h"
#include "vk_editor_light_scale.h"

namespace mkwvk::editor_lights {

/// The snapshot carries the lighting and the models (host version 38 and later)
inline bool snapshot_has_lighting(const MkwVkMapSnapshot* s) { return s && s->lighting != nullptr; }

inline Kind game_kind(uint8_t k) { return k == HOS_LIGHT_SPOT ? Kind::kSpot : k == HOS_LIGHT_AMPLIFIER ? Kind::kAmplifier : Kind::kPoint; }

inline void values_from_params(const MkwVkMapLightParams& p, Values* v) {
    std::copy(p.color, p.color + 3, v->color);
    if (p.use_temperature && p.color_temperature > 0) {   // (a colour temperature, not an RGB: the colour it gives, and the temperature for the tooltip; never black for a light that shines)
        editor_light_scale::kelvin_to_rgb(p.color_temperature, v->color);
        v->temperature = p.color_temperature;
    }
    v->intensity = p.intensity, v->radius = p.source_radius, v->range = p.attenuation_distance;
    v->inner = p.inner_angle, v->outer = p.outer_angle;
}

/// A light's identity text for the lists: its group and key, or the object's actor and the key
inline std::string join(const char* a, const char* b) { return std::string(a ? a : "") + " / " + (b ? b : ""); }

/// A placed light the map-lights feed made under one of OUR names (host/map_lights_names.h: `ML_<Scene>_u3`, `ML_<Scene>_SpareSpot00`) is not a light the game
/// ships: the user's own are shown under "Your lights" and a spare nowhere. The one place they are left out of the game's lists, counts and markers
inline bool is_our_placed_light(const char* scene, const char* key) {
    if (!key || std::strncmp(key, "ML_", 3) != 0) return false;
    const size_t n = scene ? std::strlen(scene) : 0;
    return n > 0 && std::strncmp(key + 3, scene, n) == 0 && key[3 + n] == '_';
}

/// The shipped lights of a snapshot, by source: the placed ones, those on objects, then the baked points, spots and rectangles, each in
/// the order the host gave them
inline std::vector<GameLight> game_lights(const MkwVkMapSnapshot* s) {
    std::vector<GameLight> out;
    if (!snapshot_has_lighting(s)) return out;
    const MkwVkMapLighting& l = *s->lighting;
    for (uint32_t i = 0; i < l.placed_count; i++) {
        const MkwVkMapPlacedLight& p = l.placed[i];
        if (is_our_placed_light(s->scene, p.key)) continue;
        GameLight g;
        g.source = Source::kPlaced, g.kind = game_kind(p.kind);
        g.key.source = me::LightKey::kPlaced, g.key.group = p.group, g.key.key = p.key;
        g.name = join(p.group, p.key);
        std::copy(p.position, p.position + 3, g.v.position);
        if ((g.has_direction = p.has_direction != 0)) std::copy(p.direction, p.direction + 3, g.v.direction);
        values_from_params(p.p, &g.v);
        g.found = p.p.found != 0;
        out.push_back(std::move(g));
    }
    for (uint32_t i = 0; i < l.rig_count; i++) {
        const MkwVkMapRigLight& r = l.rig[i];
        if (r.object >= s->count) continue;
        const MkwVkMapObject& o = s->objects[r.object];
        GameLight g;
        g.source = Source::kRig, g.kind = game_kind((uint8_t)(r.slot + 1));
        g.key.source = me::LightKey::kRig, g.key.key = r.key, g.key.bone = r.bone, g.key.slot = r.slot;
        g.name = join(o.actor, r.key) + (r.bone[0] ? std::string(" @ ") + r.bone : std::string());
        g.object_index = r.object, g.object = o.hash;
        std::copy(o.position, o.position + 3, g.pose.position), std::copy(o.rotation, o.rotation + 3, g.pose.rotation), std::copy(o.scale, o.scale + 3, g.pose.scale);
        g.bone = r.bone_found;
        // CONFIRMED (docs/map-data.md, "Conventions the editor uses"): the offset is turned by the object's rotation; on `Root` there is no bone pose
        // (1,408 of 1,432 applied entries are on Root, whose rest pose is the identity). The pose of any other bone is applied as it was, UNCONFIRMED; the
        // object's scale is applied to the offset provisionally.
        const bool root = std::strcmp(r.bone_found, "Root") == 0;
        if ((g.has_bone_pose = r.has_bone_pose != 0 && !root)) std::copy(r.bone_world, r.bone_world + 12, g.bone_world);
        if (r.p.has & HOS_LP_OFFSET) std::copy(r.p.offset, r.p.offset + 3, g.v.position);
        if ((g.has_direction = r.has_direction != 0)) std::copy(r.direction, r.direction + 3, g.v.direction);
        values_from_params(r.p, &g.v);
        g.found = r.p.found != 0;
        if (r.bone[0] && !r.bone_found[0]) g.note = "its bone is not in the model: placed at the object's origin";
        out.push_back(std::move(g));
    }
    static const Source baked_source[3] = {Source::kBakedPoint, Source::kBakedSpot, Source::kBakedRect};
    static const Kind baked_kind[3] = {Kind::kPoint, Kind::kSpot, Kind::kRect};
    static const char* const baked_name[3] = {"point", "spot", "rectangle"};
    for (int kind = 0; kind < 3; kind++)
        for (uint32_t i = 0; i < l.baked_count[kind]; i++) {
            const MkwVkMapBakedLight& b = l.baked[kind][i];
            GameLight g;
            g.source = baked_source[kind], g.kind = baked_kind[kind];
            g.key.source = me::LightKey::kBaked, g.key.baked_kind = baked_name[kind], g.key.index = i, g.key.checksum = baked_checksum(b.position);
            g.name = std::string("#") + std::to_string(i);
            std::copy(b.position, b.position + 3, g.v.position);
            std::copy(b.color, b.color + 3, g.v.color);   // (colour times intensity as stored: the intensity stays 1)
            g.v.radius = b.radius;
            if (kind == HOS_BAKED_SPOT) g.has_direction = true, std::copy(b.direction, b.direction + 3, g.v.direction), g.v.inner = b.inner_angle, g.v.outer = b.outer_angle;
            if (kind == HOS_BAKED_RECT) {
                g.has_direction = g.has_axes = true;
                std::copy(b.direction, b.direction + 3, g.v.direction);
                std::copy(b.axis_u, b.axis_u + 3, g.axis_u), std::copy(b.axis_v, b.axis_v + 3, g.axis_v);
                std::copy(b.extent, b.extent + 2, g.v.extent);
            }
            out.push_back(std::move(g));
        }
    return out;
}

/// The snapshot's placed objects as the merge and the boxes want them, with a table from a hash to its place (the static list's first)
struct ObjectTable {
    std::vector<ObjectInfo> info;
    std::unordered_map<uint64_t, uint32_t> by_hash;
    const ObjectInfo* find(uint64_t hash) const {
        const auto it = by_hash.find(hash);
        return it == by_hash.end() ? nullptr : &info[it->second];
    }
};

inline ObjectTable object_table(const MkwVkMapSnapshot* s) {
    ObjectTable t;
    if (!s) return t;
    t.info.resize(s->count);
    const MkwVkMapModels* models = s->models;
    for (uint32_t i = 0; i < s->count; i++) {
        const MkwVkMapObject& o = s->objects[i];
        ObjectInfo& info = t.info[i];
        std::copy(o.position, o.position + 3, info.pose.position), std::copy(o.rotation, o.rotation + 3, info.pose.rotation), std::copy(o.scale, o.scale + 3, info.pose.scale);
        info.actor = o.actor;
        info.object_class = o.object_class;
        const int32_t mi = models && models->object_model ? models->object_model[i] : -1;
        if (mi >= 0 && (uint32_t)mi < models->count) {
            const MkwVkMapModel* m = &models->models[mi];
            info.model_project = m->project ? m->project : "", info.model_name = m->name ? m->name : "";
            for (uint32_t k = 0; k < m->shape_count; k++) {   // (each shape's box, carried through its bone's rest pose when it hangs on one)
                const MkwVkMapShape& sh = m->shapes[k];
                if (!sh.has_box) continue;
                const bool on_bone = !sh.skinned && sh.bone >= 0 && (uint32_t)sh.bone < m->bone_count;
                info.shapes.push_back(eg::shape_box_in_model(sh.box_center, sh.box_extent, on_bone ? m->bones[sh.bone].world : nullptr));
                info.shape_names.push_back(sh.name);
                info.shape_index.push_back((int32_t)k);
                info.shape_materials.push_back(sh.material >= 0 && (uint32_t)sh.material < m->material_count ? m->materials[sh.material].name : "");
                const bool known = sh.material >= 0 && (uint32_t)sh.material < m->material_count;
                info.shape_class.push_back(known ? m->materials[sh.material].material_class : 7), info.shape_emissive.push_back(known ? m->materials[sh.material].emissive : 0);
                info.shape_nodes.push_back(sh.node ? sh.node : ""), info.shape_generic.push_back(sh.node_generic);
            }
            if (m->has_bound) info.has_bound = true, std::copy(m->bound_min, m->bound_min + 3, info.bound_min), std::copy(m->bound_max, m->bound_max + 3, info.bound_max);
            info.bone = [m](const std::string& name) -> const float* {
                for (uint32_t k = 0; k < m->bone_count; k++)
                    if (name == m->bones[k].name) return m->bones[k].world;
                return nullptr;
            };
        }
        t.by_hash.emplace(o.hash, i);   // (the first: the static list's)
    }
    return t;
}

/// The model of object i, or NULL
inline const MkwVkMapModel* object_model(const MkwVkMapSnapshot* s, uint32_t i) {
    if (!s || !s->models || !s->models->object_model || i >= s->count) return nullptr;
    const int32_t mi = s->models->object_model[i];
    return mi >= 0 && (uint32_t)mi < s->models->count ? &s->models->models[mi] : nullptr;
}

/// Whether the scene has the object and a material of that name in its model (for an actor's entry: some object of the actor)
inline bool emissive_target_exists(const MkwVkMapSnapshot* s, const ObjectTable& table, const me::Emissive& e) {
    if (!s) return false;
    const auto has_material = [](const MkwVkMapModel* m, const std::string& name) {
        for (uint32_t k = 0; m && k < m->material_count; k++)
            if (name == m->materials[k].name) return true;
        return false;
    };
    if (e.object) {
        const auto it = table.by_hash.find(e.object);
        return it != table.by_hash.end() && has_material(object_model(s, it->second), e.material);
    }
    for (uint32_t i = 0; i < s->count; i++)
        if (e.actor == s->objects[i].actor && has_material(object_model(s, i), e.material)) return true;
    return false;
}

}  // namespace mkwvk::editor_lights
