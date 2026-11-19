// The map editor's filters: what the editor shows and passes over. EDITOR ONLY: they never touch the game's picture and are not written to the map's file. A hidden
// thing disappears from every list, the tree, the markers, the hover and the click (which pass through to the next surface behind) and from the fly-to, and the panel says how
// many are hidden. The classes come from the host's snapshot (host/oot_model_class.h: MODEL_MAT_* of a material, MODEL_OBJ_* of an object); what the data cannot tell is
// said in the panel's one line. Pure: tests/test_editor_filter.cpp.
#pragma once

#include <cstdint>

namespace mkwvk::editor_filter {

// (the host's numbers, host/oot_model_class.h: asserted by tests/test_editor_filter.cpp against the header's text)
enum Mat { kShadowOnly = 0, kCaptureOnly, kSpecial, kWater, kDecal, kTranslucent, kCutout, kSolid, kMatCount };
enum Obj { kScenery = 0, kEnemy, kCharacter, kProp, kNoModelFirst = 4, kObjCount = 11 };

struct Filters {
    // shadow-only and capture-only surfaces are not in the picture: off. The rest on
    bool material[kMatCount] = {false, false, true, true, true, true, true, true};
    bool kind[4] = {true, true, true, true};   // scenery, enemies, characters, props: objects with a model
    bool without_model = true;                 // the effects, sounds, cameras, anchors, events, areas and logic: one switch
    bool only_emissive = false;                // "show only glowing surfaces"
    bool operator==(const Filters& o) const {
        for (int i = 0; i < kMatCount; i++)
            if (material[i] != o.material[i]) return false;
        for (int i = 0; i < 4; i++)
            if (kind[i] != o.kind[i]) return false;
        return without_model == o.without_model && only_emissive == o.only_emissive;
    }
    bool is_default() const { return *this == Filters(); }
};

inline bool object_class_shown(const Filters& f, int object_class) {
    if (object_class >= kNoModelFirst) return f.without_model;
    return object_class >= 0 && object_class < 4 ? f.kind[object_class] : true;
}

/// A surface (one shape): its object's class, its material's class and whether its material glows
inline bool shape_shown(const Filters& f, int object_class, int material_class, bool emissive) {
    if (!object_class_shown(f, object_class)) return false;
    if (material_class >= 0 && material_class < kMatCount && !f.material[material_class]) return false;
    return !f.only_emissive || emissive;
}

/// An object: shown when its kind is and, with a model, when some surface of it is. `any_shape`: the model has shapes the editor knows; one with none is judged by its kind alone.
/// Under "only glowing surfaces" an object that has no surface to glow (no model, or no known shape) is hidden
inline bool object_shown(const Filters& f, int object_class, bool any_shape, bool any_shape_shown) {
    if (!object_class_shown(f, object_class)) return false;
    if (object_class >= kNoModelFirst || !any_shape) return !f.only_emissive;
    return any_shape_shown;
}

}  // namespace mkwvk::editor_filter
