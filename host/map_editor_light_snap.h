/* (longshot) The lighting and the models of a map for the map editor's snapshot (host/map_editor_store.h; HOS_MAP_EDITOR=1): what
   host/oot_scene_light.h and host/oot_model.h hold after the worker read them, copied into the snapshot's arena. Header only, so
   tests/test_map_editor_host.py can compile it against invented readers.

   Two steps, in this order, both after mapsnap_build and with the readers' tables loaded (banc_load, sl_load): mapsnap_add_models
   (one summary per distinct model of the scene, and each object's model) and mapsnap_add_lighting (the placed, rigged and baked
   lights, the environment, the fog volumes), which needs the models for the bones a rigged light hangs on. A part that cannot be read
   leaves the rest usable and carries its reason: a model that fails is an entry with a reason and no shapes; a lighting that fails
   is a snapshot part with a reason and nothing in it. Nothing here keeps a pointer into a reader's table. */
#pragma once
#include "map_editor_store.h"
#include "oot_model.h"
#include "oot_model_class.h"
#include "oot_model_mesh.h"
#include "oot_scene_light.h"
#include <math.h>
#include <stdio.h>

/* ---------------------------------------------------------------- models */

static inline int snapmodel_float_is(const ModelParam *p, const float *want, int n) {
    for (int i = 0; i < n; i++)
        if (p->f[i] != want[i]) return 0;
    return 1;
}

/* Whether an emission-named parameter differs from the shader's default (docs/map-data.md, "Shader options and emission": the
   defaults of the parameters the game's materials use). A parameter the table does not know is at its default when every value is 0 */
static inline int snapmodel_nondefault(const ModelParam *p) {
    static const float one[4] = {1, 1, 1, 1};
    if (p->kind == MODEL_PARAM_FLOAT) {
        if (!strcmp(p->name, "ns_emission_intensity") || !strcmp(p->name, "p_bake_emission_intensity")) return p->f[0] != 1.0f;
        if (!strcmp(p->name, "p_bake_emission_single_color") || !strcmp(p->name, "p_gohst_edge_emission_color") ||
            !strcmp(p->name, "p_warp_emission_color0"))
            return !snapmodel_float_is(p, one, p->count < 4 ? p->count : 4);
        for (int i = 0; i < p->count && i < 4; i++)
            if (p->f[i] != 0.0f) return 1;
        return 0;
    }
    if (p->kind == MODEL_PARAM_OTHER) return 0;
    for (int i = 0; i < p->count && i < 4; i++)
        if (p->i[i] != 0) return 1;
    return 0;
}

static inline void snapmodel_material(SnapArena *a, const ModelFile *m, int index, MkwVkMapMaterial *out) {
    const ModelMaterial *mat = model_material(m, index);
    out->name = snap_str(a, mat->name);
    out->blend = (uint8_t)(mat->blend == MODEL_BLENDED ? HOS_BLEND_BLENDED : mat->blend == MODEL_CUTOUT ? HOS_BLEND_CUTOUT : HOS_BLEND_OPAQUE);
    out->emission_option = (int8_t)(mat->emission_option < 0 ? -1 : mat->emission_option > 0 ? 1 : 0);
    out->by_option = mat->emission_option > 0;
    out->by_map = mat->emission_samplers > 0;
    uint32_t maps = 0;
    for (int i = 0; i < mat->sampler_count; i++) maps += mat->samplers[i].emission != 0;
    MkwVkMapSampler *s = SNAP_ARRAY(a, MkwVkMapSampler, maps);
    for (int i = 0, k = 0; i < mat->sampler_count && s; i++) {
        if (!mat->samplers[i].emission) continue;
        s[k].name = snap_str(a, mat->samplers[i].name), s[k].texture = snap_str(a, mat->samplers[i].texture);
        k++;
    }
    out->emission_maps = s, out->emission_map_count = s ? maps : 0;
    MkwVkMapParam *v = SNAP_ARRAY(a, MkwVkMapParam, mat->param_count);
    for (int i = 0; i < mat->param_count && v; i++) {
        const ModelParam *p = &mat->params[i];
        v[i].name = snap_str(a, p->name);
        v[i].kind = (uint8_t)p->kind, v[i].count = (uint8_t)(p->count < 0 ? 0 : p->count > 4 ? 4 : p->count);
        v[i].nondefault = (uint8_t)snapmodel_nondefault(p);
        memcpy(v[i].f, p->f, sizeof v[i].f), memcpy(v[i].i, p->i, sizeof v[i].i);
        out->by_values |= v[i].nondefault;
    }
    out->values = v, out->value_count = v ? (uint32_t)mat->param_count : 0;
    uint32_t emitting = 0;
    for (int i = 0; i < mat->option_count; i++) emitting += mat->options[i].emission != 0;
    MkwVkMapKV *o = SNAP_ARRAY(a, MkwVkMapKV, emitting);
    for (int i = 0, k = 0; i < mat->option_count && o; i++) {
        if (!mat->options[i].emission) continue;
        o[k].key = snap_str(a, mat->options[i].name), o[k].value = snap_str(a, mat->options[i].value);
        k++;
    }
    out->options = o, out->option_count = o ? emitting : 0;
    out->material_class = (uint8_t)model_material_class(mat), out->emissive = (uint8_t)(model_material_is_emissive(mat) != 0);
}

/* One model's facts into *out. The reason is set by the caller for a model that did not load */
static inline void snapmodel_fill(SnapArena *a, const ModelFile *m, MkwVkMapModel *out) {
    const int shapes = model_shape_count(m), materials = model_material_count(m), bones = model_bone_count(m);
    const ModelBounds b = model_bounds(m);
    out->has_bound = (uint8_t)(b.found != 0);
    memcpy(out->bound_min, b.min, sizeof b.min), memcpy(out->bound_max, b.max, sizeof b.max);
    MkwVkMapShape *sh = SNAP_ARRAY(a, MkwVkMapShape, shapes);
    for (int i = 0; i < shapes && sh; i++) {
        const ModelShape *s = model_shape(m, i);
        sh[i].name = snap_str(a, s->name), sh[i].material = s->material, sh[i].bone = s->bone;
        sh[i].has_box = (uint8_t)(s->has_box != 0), sh[i].skinned = (uint8_t)(s->influences > 0);
        {   /* (the sub-object the name says, and whether that name is only the modelling tool's own) */
            char node[160];
            const ModelMaterial *mat = s->material >= 0 && s->material < materials ? model_material(m, s->material) : NULL;
            node[0] = 0;
            model_shape_node(s->name ? s->name : "", mat && mat->name ? mat->name : "", node, sizeof node);
            sh[i].node = snap_str(a, node), sh[i].node_generic = (uint8_t)(node[0] && model_node_is_generic(node));
        }
        memcpy(sh[i].box_center, s->box.center, sizeof sh[i].box_center), memcpy(sh[i].box_extent, s->box.extent, sizeof sh[i].box_extent);
    }
    MkwVkMapMaterial *mt = SNAP_ARRAY(a, MkwVkMapMaterial, materials);
    for (int i = 0; i < materials && mt; i++) snapmodel_material(a, m, i, &mt[i]);
    MkwVkMapBone *bn = SNAP_ARRAY(a, MkwVkMapBone, bones);
    for (int i = 0; i < bones && bn; i++) {
        const ModelBone *bo = model_bone(m, i);
        bn[i].name = snap_str(a, bo->name), bn[i].parent = bo->parent;
        memcpy(bn[i].world, bo->world, sizeof bn[i].world);
    }
    out->shapes = sh, out->shape_count = sh ? (uint32_t)shapes : 0;
    out->materials = mt, out->material_count = mt ? (uint32_t)materials : 0;
    out->bones = bn, out->bone_count = bn ? (uint32_t)bones : 0;
}

/* The models of the scene: for each distinct actor of banc_actor that has a model (a project and a name), the model read and
   summarised, once per distinct model (two actors may share one). Each object's model goes in object_model. Returns 0 when out of
   memory (the snapshot is not usable), else 1; *failed counts the models that did not load */
static inline int mapsnap_add_models(MapSnap *s) {
    SnapArena *a = &s->arena;
    const size_t actors = banc_actor_count(), objects = s->pub.count;
    MkwVkMapModels *ms = SNAP_ARRAY(a, MkwVkMapModels, 1);
    int32_t *object_model = SNAP_ARRAY(a, int32_t, objects);
    int32_t *actor_model = SNAP_ARRAY(a, int32_t, actors);
    MkwVkMapModel *list = SNAP_ARRAY(a, MkwVkMapModel, actors);   /* (at most one per actor) */
    if (a->failed) return 0;
    uint32_t n = 0;
    char why[160];
    for (size_t i = 0; i < actors; i++) {
        const BancActor *ac = banc_actor(i);
        actor_model[i] = -1;
        if (!ac->project || !ac->model) continue;
        for (uint32_t k = 0; k < n; k++)
            if (!strcmp(list[k].project, ac->project) && !strcmp(list[k].name, ac->model)) actor_model[i] = (int32_t)k;
        if (actor_model[i] >= 0) continue;
        MkwVkMapModel *out = &list[n];
        out->project = snap_str(a, ac->project), out->name = snap_str(a, ac->model), out->actor = snap_str(a, ac->name);
        out->reason = "";
        why[0] = 0;
        ModelFile *m = ac->model_file ? model_load(ac->project, ac->model, why, sizeof why) : NULL;
        if (m) snapmodel_fill(a, m, out), model_free(m);
        else {
            out->reason = snap_str(a, ac->model_file ? why : "the model file is not there");
            ms->failed++;
        }
        actor_model[i] = (int32_t)n++;
    }
    for (size_t i = 0; i < objects; i++) {
        object_model[i] = -1;
        const BancEntry *e = banc_entry(i);
        for (size_t k = 0; e && e->actor && k < actors; k++)   /* (the entry's actor is one of the table's: found by its place) */
            if (banc_actor(k) == e->actor) {
                object_model[i] = actor_model[k];
                break;
            }
    }
    ms->count = n, ms->models = list, ms->object_model = object_model;
    s->pub.models = ms;
    return !a->failed;
}

/* ---------------------------------------------------------------- lighting */

static inline uint32_t snaplight_has(uint32_t sl) {
    uint32_t has = 0;
    has |= sl & SL_HAS_COLOR ? HOS_LP_COLOR : 0, has |= sl & SL_HAS_TEMPERATURE ? HOS_LP_TEMPERATURE : 0;
    has |= sl & SL_HAS_INTENSITY ? HOS_LP_INTENSITY : 0, has |= sl & SL_HAS_RADIUS ? HOS_LP_RADIUS : 0;
    has |= sl & SL_HAS_INNER ? HOS_LP_INNER : 0, has |= sl & SL_HAS_OUTER ? HOS_LP_OUTER : 0;
    has |= sl & SL_HAS_ENABLE ? HOS_LP_ENABLE : 0, has |= sl & SL_HAS_ATTENUATION ? HOS_LP_ATTENUATION : 0;
    has |= sl & SL_HAS_OFFSET ? HOS_LP_OFFSET : 0, has |= sl & SL_HAS_LATLON ? HOS_LP_LATLON : 0;
    has |= sl & SL_HAS_FLICKER ? HOS_LP_FLICKER : 0;
    return has;
}

static inline void snaplight_params(SnapArena *a, const SlLight *l, MkwVkMapLightParams *p) {
    p->has = snaplight_has(l->has);
    p->use_temperature = l->use_temperature, p->enable = l->enable, p->flicker = l->flicker, p->found = (uint8_t)(l->found != 0);
    memcpy(p->color, l->color, sizeof p->color);
    p->color_temperature = l->color_temperature, p->intensity = l->intensity;
    p->inner_angle = l->inner_angle, p->outer_angle = l->outer_angle;
    p->source_radius = l->source_radius, p->attenuation_distance = l->attenuation_distance;
    memcpy(p->offset, l->position_offset, sizeof p->offset);
    p->latitude = l->latitude, p->longitude = l->longitude;
    p->flicker_speed = l->flicker_speed, p->flicker_rate = l->flicker_rate;
    p->file = snap_str(a, l->file), p->name = snap_str(a, l->name);
}

/* The axis of a spot (a placed light's or a rig light's) from its Latitude and Longitude. CONFIRMED by seven twin pairs (a placed or rig spot and
   a baked spot at one place): at latitude 0 and longitude 0 the axis is the light's own (0, -1, 0), not (0, 0, 1) as sl_direction returns.
   PROVISIONAL: (0, -cos lat, sin lat), which fits one more case at latitude -90 and misses one at -35.8; the longitude is not used, because every twin
   has longitude 0 (docs/map-data.md, "Conventions the editor uses"). One place to change when the answer is in. */
static inline void snaplight_spot_direction(float latitude, float longitude, float out[3]) {
    (void)longitude;
    const float lat = latitude * 0.01745329252f;
    out[0] = 0.0f, out[1] = -cosf(lat), out[2] = sinf(lat);
}

/* The index of the model's bone a rig entry names: the first whose name is it (exact) or begins with it; -1 for none */
static inline int snaplight_find_bone(const MkwVkMapModel *m, const char *bone, int exact) {
    if (!m || !bone || !*bone) return -1;
    const size_t len = strlen(bone);
    for (uint32_t i = 0; i < m->bone_count; i++)
        if (exact ? !strcmp(m->bones[i].name, bone) : !strncmp(m->bones[i].name, bone, len)) return (int)i;
    return -1;
}

static inline const char *snaplight_palette_name(const SlParams *p) {
    return p->name && *p->name ? p->name : p->file ? p->file : "";
}

static inline void snaplight_palette(SnapArena *a, const SlParams *params, MkwVkMapPalette *out) {
    SlPaletteSummary sm;
    sl_palette_summary(params, &sm);
    out->name = snap_str(a, snaplight_palette_name(params));
    out->has = sm.has;
    out->ambient_intensity = sm.ambient_intensity, out->hemi_intensity = sm.hemi_intensity, out->sun_intensity = sm.sun_intensity;
    out->fog_start = sm.fog_start, out->fog_end = sm.fog_end, out->exposure = sm.exposure, out->bloom_intensity = sm.bloom_intensity;
    memcpy(out->hemi_top, sm.hemi_top, sizeof out->hemi_top), memcpy(out->hemi_bottom, sm.hemi_bottom, sizeof out->hemi_bottom);
    memcpy(out->sun_color, sm.sun_color, sizeof out->sun_color), memcpy(out->fog_color, sm.fog_color, sizeof out->fog_color);
}

static inline const char *snaplight_value_text(SnapArena *a, const SlValue *v) {
    char t[160];
    switch (v->kind) {
    case SL_V_BOOL: snprintf(t, sizeof t, "%s", v->v[0] != 0 ? "true" : "false"); break;
    case SL_V_NUMBER: snprintf(t, sizeof t, "%g", (double)v->v[0]); break;
    case SL_V_COLOR: snprintf(t, sizeof t, "%g %g %g %g", (double)v->v[0], (double)v->v[1], (double)v->v[2], (double)v->v[3]); break;
    case SL_V_VEC3: snprintf(t, sizeof t, "%g %g %g", (double)v->v[0], (double)v->v[1], (double)v->v[2]); break;
    default: return snap_str(a, v->str);
    }
    return snap_str(a, t);
}

static inline void snaplight_env_light(const SlEnvLight *src, MkwVkMapEnvLight *out) {
    const SlParams *p = &src->params;
    const SlValue *dir = sl_param(p, "Direction"), *inten = sl_param(p, "Intensity"), *en = sl_param(p, "Enable");
    const SlValue *a = sl_param(p, src->kind == SL_ENV_DIRECTIONAL ? "DiffuseColor" : "SkyColor");
    const SlValue *b = sl_param(p, src->kind == SL_ENV_DIRECTIONAL ? "BacksideColor" : "GroundColor");
    out->kind = src->kind;
    out->enable = en ? en->v[0] != 0 : 1;
    if (dir && dir->kind == SL_V_VEC3) out->has_direction = 1, memcpy(out->direction, dir->v, sizeof out->direction);
    if (inten) out->intensity = inten->v[0];
    if (a && a->kind == SL_V_COLOR) memcpy(out->color_a, a->v, sizeof out->color_a);
    if (b && b->kind == SL_V_COLOR) memcpy(out->color_b, b->v, sizeof out->color_b);
}

#define SNAPLIGHT_FOG_VALUES 32
#define SNAPLIGHT_RIGS_PER_OBJECT 16

/* The lighting of the scene: reads sl_*, which needs sl_load to have succeeded (sl_ok 0: the part carries `why` and is empty).
   Returns 0 when out of memory */
static inline int mapsnap_add_lighting(MapSnap *s, int sl_ok, const char *why, uint32_t failures) {
    SnapArena *a = &s->arena;
    MkwVkMapLighting *l = SNAP_ARRAY(a, MkwVkMapLighting, 1);
    if (a->failed) return 0;
    s->pub.lighting = l;
    l->reason = snap_str(a, sl_ok ? "" : why && *why ? why : "the lighting was not read");
    if (!sl_ok) return !a->failed;
    l->failures = failures;
    /* 1. placed lights */
    const size_t placed = sl_placed_count();
    MkwVkMapPlacedLight *pl = SNAP_ARRAY(a, MkwVkMapPlacedLight, placed);
    for (size_t i = 0; i < placed && pl; i++) {
        const SlPlacedLight *src = sl_placed(i);
        pl[i].group = snap_str(a, src->group), pl[i].key = snap_str(a, src->name), pl[i].kind = src->kind;
        memcpy(pl[i].position, src->position, sizeof pl[i].position);
        if (src->flags & SL_PLACED_LATLON) pl[i].has_direction = 1, snaplight_spot_direction(src->latitude, src->longitude, pl[i].direction);
        snaplight_params(a, &src->light, &pl[i].p);
    }
    l->placed = pl, l->placed_count = pl ? (uint32_t)placed : 0;
    /* 2. lights rigged to objects, one per placed object, entry and setting */
    uint32_t rigs = 0;
    size_t idx[SNAPLIGHT_RIGS_PER_OBJECT];
    for (uint32_t o = 0; o < s->pub.count; o++) {
        const size_t n = sl_rig_for_object(s->pub.objects[o].hash, idx, SNAPLIGHT_RIGS_PER_OBJECT);
        for (size_t k = 0; k < n && k < SNAPLIGHT_RIGS_PER_OBJECT; k++)
            for (int slot = 0; slot < 3; slot++) rigs += sl_rig(idx[k])->has_slot[slot] != 0;
    }
    MkwVkMapRigLight *rg = SNAP_ARRAY(a, MkwVkMapRigLight, rigs);
    uint32_t made = 0;
    for (uint32_t o = 0; o < s->pub.count && rg; o++) {
        const size_t n = sl_rig_for_object(s->pub.objects[o].hash, idx, SNAPLIGHT_RIGS_PER_OBJECT);
        const int32_t mi = s->pub.models ? s->pub.models->object_model[o] : -1;
        const MkwVkMapModel *model = mi >= 0 ? &s->pub.models->models[mi] : NULL;
        for (size_t k = 0; k < n && k < SNAPLIGHT_RIGS_PER_OBJECT; k++) {
            const SlRig *r = sl_rig(idx[k]);
            char key[160];
            if (r->key_kind == SL_RIG_INSTANCE) snprintf(key, sizeof key, "instance:%016llx", (unsigned long long)r->instance_id);
            else if (r->key_kind == SL_RIG_ACTOR) snprintf(key, sizeof key, "actor:%s", r->actor);
            else snprintf(key, sizeof key, "bone:%s", r->bone ? r->bone : "");
            const int bone = snaplight_find_bone(model, r->bone, r->bone_exact);
            for (int slot = 0; slot < 3; slot++) {
                if (!r->has_slot[slot]) continue;
                MkwVkMapRigLight *out = &rg[made++];
                out->object = o, out->key = snap_str(a, key), out->bone = snap_str(a, r->bone), out->slot = (uint8_t)slot;
                out->bone_found = bone >= 0 ? model->bones[bone].name : "";
                out->exact = r->bone_exact;
                if (bone >= 0) out->has_bone_pose = 1, memcpy(out->bone_world, model->bones[bone].world, sizeof out->bone_world);
                snaplight_params(a, &r->slot[slot], &out->p);
                if (r->slot[slot].has & SL_HAS_LATLON)
                    out->has_direction = 1, snaplight_spot_direction(r->slot[slot].latitude, r->slot[slot].longitude, out->direction);
            }
        }
    }
    l->rig = rg, l->rig_count = rg ? made : 0;
    /* 3. the baked list */
    for (int kind = 0; kind < 3; kind++) {
        const size_t count = sl_baked_count(kind);
        MkwVkMapBakedLight *bl = SNAP_ARRAY(a, MkwVkMapBakedLight, count);
        for (size_t i = 0; i < count && bl; i++) {
            const SlBaked *src = sl_baked(kind, i);
            SlBakedReading rd;
            sl_baked_reading(src, &rd);
            bl[i].kind = (uint8_t)kind, bl[i].n = src->n;
            memcpy(bl[i].raw, src->raw, sizeof bl[i].raw);
            memcpy(bl[i].position, rd.position, sizeof bl[i].position), memcpy(bl[i].direction, rd.direction, sizeof bl[i].direction);
            memcpy(bl[i].color, rd.color, sizeof bl[i].color);
            bl[i].inner_angle = rd.inner_angle, bl[i].outer_angle = rd.outer_angle, bl[i].radius = rd.radius;
            memcpy(bl[i].axis_u, rd.axis_u, sizeof bl[i].axis_u), memcpy(bl[i].axis_v, rd.axis_v, sizeof bl[i].axis_v);
            memcpy(bl[i].extent, rd.extent, sizeof bl[i].extent);
            bl[i].weight = rd.weight;
        }
        l->baked[kind] = bl, l->baked_count[kind] = bl ? (uint32_t)count : 0;
    }
    /* 4. the environment */
    const SlEnv *env = sl_env();
    if (env) {
        l->env_set = snap_str(a, env->env_set), l->world = snap_str(a, env->world);
        const SlValue *az = sl_param(&env->world_params, "MainLightAzimuth"), *el = sl_param(&env->world_params, "MainLightElevation");
        if (az && el) l->has_main_light = 1, l->main_light_azimuth = az->v[0], l->main_light_elevation = el->v[0];
        MkwVkMapEnvLight *el_out = SNAP_ARRAY(a, MkwVkMapEnvLight, env->light_count);
        for (size_t i = 0; i < env->light_count && el_out; i++) snaplight_env_light(&env->lights[i], &el_out[i]);
        l->env_lights = el_out, l->env_light_count = el_out ? (uint32_t)env->light_count : 0;
        MkwVkMapEnvSlot *sl = SNAP_ARRAY(a, MkwVkMapEnvSlot, env->slot_count);
        for (size_t i = 0; i < env->slot_count && sl; i++) {
            const SlSlot *src = &env->slots[i];
            sl[i].slot = src->slot, sl[i].condition = snap_str(a, src->condition), sl[i].file = snap_str(a, src->file);
            sl[i].is_table = src->slot == SL_SLOT_BLUESKY || src->slot == SL_SLOT_CLOUDY;
            if (!sl[i].is_table && src->index >= 0 && (size_t)src->index < env->palette_count)
                sl[i].has_palette = 1, snaplight_palette(a, &env->palettes[src->index].params, &sl[i].palette);
            if (sl[i].is_table && src->index >= 0 && (size_t)src->index < env->table_count) {
                const SlTimeTable *t = &env->tables[src->index];
                MkwVkMapTimeEntry *te = SNAP_ARRAY(a, MkwVkMapTimeEntry, t->entry_count);
                for (size_t k = 0; k < t->entry_count && te; k++) {
                    const SlTimeEntry *e = &t->entries[k];
                    te[k].name = snap_str(a, e->name), te[k].hour = e->hour, te[k].minute = e->minute, te[k].blend_time = e->blend_time;
                    if (e->palette >= 0 && (size_t)e->palette < env->palette_count)
                        te[k].has_palette = 1, snaplight_palette(a, &env->palettes[e->palette].params, &te[k].palette);
                }
                sl[i].entries = te, sl[i].entry_count = te ? (uint32_t)t->entry_count : 0;
            }
        }
        l->slots = sl, l->slot_count = sl ? (uint32_t)env->slot_count : 0;
    }
    /* 5. the fog volumes */
    const size_t fogs = sl_fog_count();
    MkwVkMapFog *fg = SNAP_ARRAY(a, MkwVkMapFog, fogs);
    for (size_t i = 0; i < fogs && fg; i++) {
        const SlFogVolume *src = sl_fog(i);
        fg[i].hash = src->hash, fg[i].list = src->list, fg[i].has = src->has;
        memcpy(fg[i].translate, src->translate, sizeof fg[i].translate), memcpy(fg[i].rotate, src->rotate, sizeof fg[i].rotate);
        memcpy(fg[i].scale, src->scale, sizeof fg[i].scale);
        fg[i].fog_params = snap_str(a, src->fog_params);
        if (!src->params) continue;
        const size_t nv = src->params->count < SNAPLIGHT_FOG_VALUES ? src->params->count : SNAPLIGHT_FOG_VALUES;
        MkwVkMapKV *kv = SNAP_ARRAY(a, MkwVkMapKV, nv);
        for (size_t k = 0; k < nv && kv; k++)
            kv[k].key = snap_str(a, src->params->values[k].key), kv[k].value = snaplight_value_text(a, &src->params->values[k]);
        fg[i].values = kv, fg[i].value_count = kv ? (uint32_t)nv : 0;
    }
    l->fog = fg, l->fog_count = fg ? (uint32_t)fogs : 0;
    /* 6. the light time tables, and how many placed objects name one */
    uint32_t times = 0;
    for (size_t t = 0; t < sl_light_time_table_count(); t++) times += (uint32_t)sl_light_time_table(t)->count;
    MkwVkMapLightTime *lt = SNAP_ARRAY(a, MkwVkMapLightTime, times);
    for (size_t t = 0, k = 0; t < sl_light_time_table_count() && lt; t++) {
        const SlLightTimeTable *tb = sl_light_time_table(t);
        for (size_t e = 0; e < tb->count; e++, k++) {
            lt[k].table = snap_str(a, tb->name), lt[k].entry = snap_str(a, tb->entries[e].entry_name), lt[k].hour = tb->entries[e].hour;
            memcpy(lt[k].color, tb->entries[e].color, sizeof lt[k].color), lt[k].intensity = tb->entries[e].intensity;
        }
    }
    l->light_times = lt, l->light_time_count = lt ? times : 0;
    for (uint32_t o = 0; o < s->pub.count; o++) l->object_time_keys += *sl_object_time_key(s->pub.objects[o].hash) != 0;
    return !a->failed;
}
