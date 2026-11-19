/* (longshot) The classes of materials and placed objects: host/oot_model_class.h */
#include "oot_model_class.h"
#include <string.h>

static int has_prefix(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

/* case-blind: the game's names are camel case, so "AirWall" and "Airwall" are one word */
static int has_word(const char *s, const char *w) {
    const size_t k = strlen(w);
    for (; *s; s++) {
        size_t j = 0;
        while (j < k && s[j] && (s[j] >= 'A' && s[j] <= 'Z' ? s[j] | 32 : s[j]) == w[j]) j++;
        if (j == k) return 1;
    }
    return 0;
}

int model_material_class(const ModelMaterial *m) {
    if (!m) return MODEL_MAT_SOLID;
    const char *v = model_material_render(m, "gsys_dynamic_depth_shadow_only"), *w = model_material_render(m, "gsys_static_depth_shadow_only");
    if ((v && !strcmp(v, "1")) || (w && !strcmp(w, "1"))) return MODEL_MAT_SHADOW_ONLY;
    v = model_material_render(m, "gsys_cube_map_only");
    if (v && !strcmp(v, "1")) return MODEL_MAT_CAPTURE_ONLY;
    if (m->archive && m->archive[0] && strcmp(m->archive, "Model")) return MODEL_MAT_SPECIAL;
    v = model_material_render(m, "gsys_pass");
    if (model_material_option(m, "o_water_type") || model_material_option(m, "o_water_volume") || (v && !strcmp(v, "xlu_water"))) return MODEL_MAT_WATER;
    if (v && !strcmp(v, "seal")) return MODEL_MAT_DECAL;
    return m->blend == MODEL_BLENDED ? MODEL_MAT_TRANSLUCENT : m->blend == MODEL_CUTOUT ? MODEL_MAT_CUTOUT : MODEL_MAT_SOLID;
}

int model_material_is_emissive(const ModelMaterial *m) { return m && (m->emission_samplers > 0 || m->emission_option > 0); }

const char *model_material_class_name(int cls) {
    static const char *const names[MODEL_MAT_CLASS_COUNT] = {"shadow-only", "capture-only", "special", "water", "decal", "translucent", "cutout", "solid"};
    return cls >= 0 && cls < MODEL_MAT_CLASS_COUNT ? names[cls] : "";
}

int model_object_class(const char *name, int has_model) {
    if (!name) return MODEL_OBJ_LOGIC;
    if (has_model) {
        if (has_prefix(name, "Enemy_")) return MODEL_OBJ_ENEMY;
        if (has_prefix(name, "Land_")) return MODEL_OBJ_SCENERY;
        if (has_prefix(name, "Npc_") || has_prefix(name, "NPC_") || has_prefix(name, "Animal_") || has_prefix(name, "EnvironmentalAnimal_") || has_prefix(name, "Scrub_")) return MODEL_OBJ_CHARACTER;
        return MODEL_OBJ_PROP;
    }
    if (has_prefix(name, "EftLoc") || has_prefix(name, "Eftloc")) return MODEL_OBJ_EFFECT;
    if (has_word(name, "sound") || has_word(name, "bgm")) return MODEL_OBJ_SOUND;
    if (has_word(name, "camera")) return MODEL_OBJ_CAMERA;
    if (has_word(name, "anchor") || has_prefix(name, "StartPos")) return MODEL_OBJ_ANCHOR;
    if (has_word(name, "event") || has_word(name, "attention") || has_word(name, "interestspot") || has_word(name, "request")) return MODEL_OBJ_EVENT;
    if (has_word(name, "area") || has_word(name, "airwall") || has_word(name, "volume") || has_word(name, "forbid") || has_word(name, "cull")) return MODEL_OBJ_AREA;
    return MODEL_OBJ_LOGIC;
}

const char *model_object_class_name(int cls) {
    static const char *const names[MODEL_OBJ_CLASS_COUNT] = {"scenery", "enemy", "character", "prop", "effect", "sound", "camera", "anchor", "event", "area", "logic"};
    return cls >= 0 && cls < MODEL_OBJ_CLASS_COUNT ? names[cls] : "";
}

int model_object_class_is_drawn(int cls) { return cls == MODEL_OBJ_SCENERY || cls == MODEL_OBJ_CHARACTER || cls == MODEL_OBJ_PROP || cls == MODEL_OBJ_ENEMY; }
