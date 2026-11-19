/* The map editor's snapshot of lighting and models (host/map_editor_light_snap.h, host/map_editor_store.h) over invented readers: the three
   reader interfaces (host/oot_banc.h, host/oot_scene_light.h, host/oot_model.h) are stubbed here with a made-up scene, and the snapshot
   is built from them and read back. tests/test_map_editor_light_snap.py compiles and runs it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "map_editor_light_snap.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* ---------------------------------------------------------------- the placed objects: four entries of four actors */
static char scene_name[] = "Test_Scene";
static BancActor actors[4];   /* sorted by name: Broken, Lamp, Lamp2, Rock */
static BancEntry entries[5];
static size_t entry_n = 5;
const char *banc_scene(void) { return scene_name; }
size_t banc_count(void) { return entry_n; }
const BancEntry *banc_entry(size_t i) { return i < entry_n ? &entries[i] : NULL; }
size_t banc_actor_count(void) { return 4; }
const BancActor *banc_actor(size_t i) { return i < 4 ? &actors[i] : NULL; }
const BancEntry *banc_find(uint64_t hash) { for (size_t i = 0; i < entry_n; i++) if (entries[i].hash == hash) return &entries[i]; return NULL; }

static void banc_table(void) {
    memset(actors, 0, sizeof actors), memset(entries, 0, sizeof entries);
    actors[0] = (BancActor){"Broken", "ProjB", "ModelB", 1};
    actors[1] = (BancActor){"Lamp", "ProjL", "ModelL", 1};
    actors[2] = (BancActor){"Lamp2", "ProjL", "ModelL", 1};   /* (the same model as Lamp: one summary) */
    actors[3] = (BancActor){"Rock", NULL, NULL, 0};
    entries[0] = (BancEntry){&actors[1], NULL, 0xA1, {10, 0, 0}, {0, 1.5f, 0}, {1, 1, 1}, BANC_HAS_TRANSLATE | BANC_HAS_ROTATE, BANC_STATIC};
    entries[1] = (BancEntry){&actors[2], NULL, 0xA2, {20, 0, 0}, {0, 0, 0}, {2, 2, 2}, BANC_HAS_TRANSLATE | BANC_HAS_SCALE, BANC_DYNAMIC};
    entries[2] = (BancEntry){&actors[3], NULL, 0xC3, {30, 0, 0}, {0, 0, 0}, {1, 1, 1}, BANC_HAS_TRANSLATE, BANC_STATIC};
    entries[3] = (BancEntry){&actors[0], NULL, 0xD4, {40, 0, 0}, {0, 0, 0}, {1, 1, 1}, BANC_HAS_TRANSLATE, BANC_STATIC};
    entries[4] = (BancEntry){NULL, NULL, 0xE5, {50, 0, 0}, {0, 0, 0}, {1, 1, 1}, BANC_HAS_TRANSLATE, BANC_STATIC};   /* (no actor: its pack could not be read) */
}

/* ---------------------------------------------------------------- the model reader: ModelL is read, ModelB fails */
struct ModelFile { int unused; };
static struct ModelFile the_model;
static int models_loaded, models_freed, cache_freed;
ModelFile *model_load(const char *project, const char *model, char *why, size_t cap) {
    models_loaded++;
    if (!strcmp(project, "ProjL") && !strcmp(model, "ModelL")) return &the_model;
    snprintf(why, cap, "not a model file (bad magic)");
    return NULL;
}
void model_free(ModelFile *m) { (void)m, models_freed++; }
void model_cache_free(void) { cache_freed++; }

static ModelShape shapes[2] = {{"Body", 0, 0, 0, 0, 100, 300, 1, NULL, 0, NULL, 1, {{0, 1, 0}, {1, 1, 1}}, NULL, 0, {0}},
                               {"Glass", 0, 1, 1, 0, 40, 60, 1, NULL, 0, NULL, 1, {{0, 1.5f, 0}, {0.5f, 0.5f, 0.5f}}, NULL, 0, {0}}};
static ModelSampler samplers0[3] = {{"_a0", "Tex_Body", 0}, {"_ec0", "Tex_Body_em", 1}, {"_n0", "Tex_Body_n", 0}};
static ModelParam params0[3] = {{"ns_emission_intensity", MODEL_PARAM_FLOAT, 1, {4, 0, 0, 0}, {0}},
                                {"p_bake_emission_single_color", MODEL_PARAM_FLOAT, 4, {1, 1, 1, 1}, {0}},
                                {"p_warp_emission_intensity", MODEL_PARAM_FLOAT, 1, {0, 0, 0, 0}, {0}}};
static ModelOption options0[3] = {{"ns_enable_emission", "1", 1}, {"ns_emission_select", "3", 1}, {"gsys_something", "x", 0}};
static ModelMaterial materials[2] = {
    {"Mat_Body", "Model", "model", 3, samplers0, 3, params0, 3, options0, 0, NULL, MODEL_OPAQUE, 1, 1},
    {"Mat_Glass", "Model", "model", 0, NULL, 0, NULL, 0, NULL, 0, NULL, MODEL_BLENDED, 0, -1}};
static ModelBone bones[2] = {{"Root", -1, 0, -1, 0, {1, 1, 1}, {0, 0, 0, 0}, {0, 0, 0}, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}},
                             {"Head", 0, 1, -1, 0, {1, 1, 1}, {0, 0, 0, 0}, {0, 1, 0}, {1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0}}};
const char *model_name(const ModelFile *m) { (void)m; return "ModelL"; }
const char *model_file_name(const ModelFile *m) { (void)m; return "ProjL.ModelL"; }
int model_shape_count(const ModelFile *m) { (void)m; return 2; }
const ModelShape *model_shape(const ModelFile *m, int i) { (void)m; return i >= 0 && i < 2 ? &shapes[i] : NULL; }
int model_material_count(const ModelFile *m) { (void)m; return 2; }
const ModelMaterial *model_material(const ModelFile *m, int i) { (void)m; return i >= 0 && i < 2 ? &materials[i] : NULL; }
int model_bone_count(const ModelFile *m) { (void)m; return 2; }
/* (version 43: the classes and the node split, host/oot_model_class.c and host/oot_model_mesh.c, stubbed: their own tests check the rules) */
int model_material_class(const ModelMaterial *m) { return m && m->blend == MODEL_CUTOUT ? 6 : 7; }
int model_material_is_emissive(const ModelMaterial *m) { return m && (m->emission_samplers > 0 || m->emission_option > 0); }
int model_object_class(const char *name, int has_model) { return has_model ? (name && !strncmp(name, "Land_", 5) ? 0 : 3) : 10; }
int model_shape_node(const char *shape_name, const char *material_name, char *node, size_t cap) { (void)shape_name, (void)material_name; snprintf(node, cap, "Stub"); return 1; }
int model_node_is_generic(const char *node) { return node && node[0] == 'p'; }
const ModelBone *model_bone(const ModelFile *m, int i) { (void)m; return i >= 0 && i < 2 ? &bones[i] : NULL; }
ModelBounds model_bounds(const ModelFile *m) { (void)m; return (ModelBounds){1, {-1, 0, -1}, {1, 2, 1}, 2}; }

/* ---------------------------------------------------------------- the lighting reader */
static SlPlacedLight placed[2];
static SlRig rigs[3];
static SlBaked baked_points[1], baked_spots[2], baked_rects[1];
static SlEnv env;
static SlEnvLight env_lights[2];
static SlValue light_values[3], world_values[2], fog_param_values[2];
static SlParams fog_params;
static SlFogVolume fog[1];
static SlPalette palettes[1];
static SlSlot slots[2];
static SlTimeEntry time_entries[2];
static SlTimeTable tables[1];
static SlLightTime light_times[2];
static SlLightTimeTable light_time_tables[1];

void sl_direction(float latitude, float longitude, float out[3]) {
    const float la = latitude * 0.01745329252f, lo = longitude * 0.01745329252f;
    out[0] = cosf(la) * sinf(lo), out[1] = sinf(la), out[2] = cosf(la) * cosf(lo);
}
size_t sl_placed_count(void) { return 2; }
const SlPlacedLight *sl_placed(size_t i) { return i < 2 ? &placed[i] : NULL; }
size_t sl_rig_count(void) { return 3; }
const SlRig *sl_rig(size_t i) { return i < 3 ? &rigs[i] : NULL; }
size_t sl_rig_for_object(uint64_t hash, size_t *out, size_t cap) {
    const BancEntry *e = banc_find(hash);
    size_t n = 0;
    for (size_t i = 0; e && i < 3; i++) {
        const SlRig *r = &rigs[i];
        if ((r->key_kind == SL_RIG_ACTOR && e->actor && !strcmp(r->actor, e->actor->name)) || (r->key_kind == SL_RIG_INSTANCE && r->instance_id == hash)) {
            if (out && n < cap) out[n] = i;
            n++;
        }
    }
    return n;
}
const SlEnv *sl_env(void) { return &env; }
size_t sl_fog_count(void) { return 1; }
const SlFogVolume *sl_fog(size_t i) { return i < 1 ? &fog[i] : NULL; }
static size_t baked_n[3] = {1, 2, 1};
size_t sl_baked_count(int kind) { return baked_n[kind]; }
const SlBaked *sl_baked(int kind, size_t i) {
    if (i >= baked_n[kind]) return NULL;
    return kind == SL_BAKED_POINT ? &baked_points[i] : kind == SL_BAKED_SPOT ? &baked_spots[i] : &baked_rects[i];
}
void sl_baked_reading(const SlBaked *b, SlBakedReading *o) {
    memset(o, 0, sizeof *o);
    o->kind = b->kind;
    memcpy(o->position, b->raw, sizeof o->position);
    if (b->kind == SL_BAKED_SPOT) o->direction[1] = -1, o->inner_angle = b->raw[9], o->outer_angle = b->raw[10], o->radius = b->raw[12];
    if (b->kind == SL_BAKED_RECT) o->axis_u[0] = 1, o->axis_v[2] = 1, o->direction[1] = -1, o->extent[0] = b->raw[12], o->extent[1] = b->raw[13], o->weight = b->raw[14];
    if (b->kind == SL_BAKED_POINT) o->radius = b->raw[6];
}
const SlValue *sl_param(const SlParams *p, const char *key) {
    for (size_t i = 0; i < p->count; i++) if (!strcmp(p->values[i].key, key)) return &p->values[i];
    return NULL;
}
void sl_palette_summary(const SlParams *p, SlPaletteSummary *o) {
    memset(o, 0, sizeof *o);
    const SlValue *a = sl_param(p, "AmbientIntensity");
    if (a) o->has |= SL_PS_AMBIENT, o->ambient_intensity = a->v[0];
    const SlValue *e = sl_param(p, "ExposureValue");
    if (e) o->has |= SL_PS_EXPOSURE, o->exposure = e->v[0];
}
size_t sl_light_time_table_count(void) { return 1; }
const SlLightTimeTable *sl_light_time_table(size_t i) { return i < 1 ? &light_time_tables[i] : NULL; }
const char *sl_object_time_key(uint64_t hash) { return hash == 0xA1 ? "Table_A" : ""; }

static void light_table(void) {
    memset(placed, 0, sizeof placed), memset(rigs, 0, sizeof rigs), memset(&env, 0, sizeof env);
    placed[0].group = "GroupA", placed[0].name = "Lamp_01", placed[0].kind = SL_SPOT, placed[0].flags = SL_PLACED_LATLON, placed[0].position[1] = 3;
    placed[0].latitude = 90, placed[0].light.found = 1, placed[0].light.has = SL_HAS_COLOR | SL_HAS_INTENSITY | SL_HAS_INNER | SL_HAS_OUTER | SL_HAS_ATTENUATION;
    placed[0].light.color[0] = 1, placed[0].light.color[1] = 0.5f, placed[0].light.intensity = 20, placed[0].light.inner_angle = 15, placed[0].light.outer_angle = 30;
    placed[0].light.attenuation_distance = 9, placed[0].light.file = "Light/Spot_A.bgyml", placed[0].light.name = "SpotA";
    placed[1].group = "GroupA", placed[1].name = "Lamp_02", placed[1].kind = SL_POINT, placed[1].position[0] = 5;
    /* rig 0: every Lamp, its bone Head exactly, a point slot and a spot slot; rig 1: the instance 0xC3 (a Rock: no model), no bone; rig 2: a Lamp's bone that is not there */
    rigs[0].key_kind = SL_RIG_ACTOR, rigs[0].actor = "Lamp", rigs[0].bone = "Head", rigs[0].bone_exact = 1, rigs[0].has_slot[0] = rigs[0].has_slot[1] = 1;
    rigs[0].slot[0].found = 1, rigs[0].slot[0].has = SL_HAS_OFFSET | SL_HAS_INTENSITY, rigs[0].slot[0].position_offset[0] = 0.5f, rigs[0].slot[0].intensity = 4;
    rigs[0].slot[1].found = 1, rigs[0].slot[1].has = SL_HAS_LATLON, rigs[0].slot[1].latitude = 0, rigs[0].slot[1].longitude = 90;
    rigs[1].key_kind = SL_RIG_INSTANCE, rigs[1].instance_id = 0xC3, rigs[1].bone = "", rigs[1].has_slot[0] = 1, rigs[1].slot[0].found = 0;
    rigs[2].key_kind = SL_RIG_ACTOR, rigs[2].actor = "Lamp", rigs[2].bone = "Hea", rigs[2].bone_exact = 0, rigs[2].has_slot[2] = 1, rigs[2].slot[2].found = 1;   /* (a prefix of Head) */
    memset(baked_points, 0, sizeof baked_points), memset(baked_spots, 0, sizeof baked_spots), memset(baked_rects, 0, sizeof baked_rects);
    baked_points[0].kind = SL_BAKED_POINT, baked_points[0].n = 7, baked_points[0].raw[0] = 1, baked_points[0].raw[1] = 2, baked_points[0].raw[2] = 3, baked_points[0].raw[6] = 0.3f;
    baked_spots[1].kind = SL_BAKED_SPOT, baked_spots[1].n = 13, baked_spots[1].raw[0] = 4, baked_spots[1].raw[9] = 12, baked_spots[1].raw[10] = 45;
    baked_rects[0].kind = SL_BAKED_RECT, baked_rects[0].n = 15, baked_rects[0].raw[1] = 6, baked_rects[0].raw[12] = 2, baked_rects[0].raw[13] = 1, baked_rects[0].raw[14] = 0.5f;
    /* the environment: a directional light, a hemisphere, a default palette slot and a bluesky table of two entries */
    memset(env_lights, 0, sizeof env_lights), memset(light_values, 0, sizeof light_values), memset(world_values, 0, sizeof world_values);
    light_values[0] = (SlValue){"Direction", SL_V_VEC3, {0, -1, 0, 0}, 0, NULL};
    light_values[1] = (SlValue){"Intensity", SL_V_NUMBER, {2.5f, 0, 0, 0}, 0, NULL};
    light_values[2] = (SlValue){"DiffuseColor", SL_V_COLOR, {1, 0.9f, 0.8f, 1}, 0, NULL};
    env_lights[0].kind = SL_ENV_DIRECTIONAL, env_lights[0].params = (SlParams){"x", "", 1, 3, light_values};
    env_lights[1].kind = SL_ENV_HEMISPHERE;
    world_values[0] = (SlValue){"MainLightAzimuth", SL_V_NUMBER, {120, 0, 0, 0}, 0, NULL};
    world_values[1] = (SlValue){"MainLightElevation", SL_V_NUMBER, {35, 0, 0, 0}, 0, NULL};
    static SlValue pal_values[2];
    pal_values[0] = (SlValue){"AmbientIntensity", SL_V_NUMBER, {0.4f, 0, 0, 0}, 0, NULL};
    pal_values[1] = (SlValue){"ExposureValue", SL_V_NUMBER, {-1, 0, 0, 0}, 0, NULL};
    palettes[0].kind = SL_PAL_ENV, palettes[0].params = (SlParams){"Pal_Day.bgyml", "Pal_Day", 1, 2, pal_values};
    time_entries[0] = (SlTimeEntry){"Sunrise", 6, 30, 1, 2.0f, "Hermit", 0, {0}, 0, 0, "Pal_Day", 0};
    time_entries[1] = (SlTimeEntry){"Night", 22, 0, 0, 1.0f, "", 0, {0}, 0, 0, "Pal_Missing", -1};
    tables[0] = (SlTimeTable){{"t", "", 1, 0, NULL}, 2, time_entries};
    slots[0] = (SlSlot){SL_SLOT_DEFAULT, NULL, "Pal_Day.bgyml", 0};
    slots[1] = (SlSlot){SL_SLOT_BLUESKY, "Cond_X", "Table_Sky", 0};
    env.env_set = "SetA", env.world = "WorldA", env.world_params = (SlParams){"w", "", 1, 2, world_values};
    env.light_count = 2, env.lights = env_lights, env.slot_count = 2, env.slots = slots, env.palette_count = 1, env.palettes = palettes, env.table_count = 1, env.tables = tables;
    fog_param_values[0] = (SlValue){"EnableFog1", SL_V_BOOL, {1, 0, 0, 0}, 1, NULL};
    fog_param_values[1] = (SlValue){"Fog1Params.NearDensity", SL_V_NUMBER, {0.25f, 0, 0, 0}, 0, NULL};
    fog_params = (SlParams){"Fog_A.bgyml", "FogA", 1, 2, fog_param_values};
    fog[0] = (SlFogVolume){0x77, 0, {1, 2, 3}, {0, 0, 0}, {4, 4, 4}, BANC_HAS_TRANSLATE | BANC_HAS_SCALE, "FogA", &fog_params};
    light_times[0] = (SlLightTime){"Table_A", 6, {1, 1, 1, 1}, 0.5f, "Dawn"};
    light_times[1] = (SlLightTime){"Table_A", 20, {1, 0.5f, 0.2f, 1}, 2.0f, "Dusk"};
    light_time_tables[0] = (SlLightTimeTable){"Table_A", 2, light_times};
}

static MapSnap *build(int lighting_ok) {
    banc_table(), light_table();
    MapSnap *s = mapsnap_build();
    CHECK(s);
    CHECK(mapsnap_add_models(s));
    CHECK(mapsnap_add_lighting(s, lighting_ok, lighting_ok ? "" : "no lighting files", lighting_ok ? 2 : 0));
    return s;
}

static int near(float a, float b) { return fabsf(a - b) <= 1e-4f * (1.0f + fabsf(b)); }

static void models_part(void) {
    models_loaded = models_freed = cache_freed = 0;
    MapSnap *s = build(1);
    const MkwVkMapModels *m = s->pub.models;
    CHECK(m && m->count == 2 && m->failed == 1);
    CHECK(models_loaded == 2 && models_freed == 1);   /* (Lamp and Lamp2 share one summary; Broken's load failed) */
    CHECK(m->object_model[0] == m->object_model[1] && m->object_model[0] >= 0 && m->object_model[2] == -1 && m->object_model[4] == -1);
    const MkwVkMapModel *broken = NULL, *lamp = NULL;
    for (uint32_t i = 0; i < m->count; i++) {
        if (!strcmp(m->models[i].project, "ProjB")) broken = &m->models[i];
        else lamp = &m->models[i];
    }
    CHECK(broken && !strcmp(broken->reason, "not a model file (bad magic)") && broken->shape_count == 0 && !broken->shapes && !broken->has_bound);
    CHECK(m->object_model[3] == (int32_t)(broken - m->models));
    CHECK(lamp && !strcmp(lamp->reason, "") && !strcmp(lamp->name, "ModelL") && !strcmp(lamp->actor, "Lamp") && lamp->has_bound && lamp->bound_max[1] == 2 && lamp->bound_min[0] == -1);
    CHECK(lamp->shape_count == 2 && !strcmp(lamp->shapes[0].name, "Body") && lamp->shapes[0].material == 0 && lamp->shapes[0].has_box && lamp->shapes[0].box_center[1] == 1);
    CHECK(lamp->shapes[1].bone == 1 && lamp->shapes[1].box_extent[0] == 0.5f);
    CHECK(lamp->bone_count == 2 && !strcmp(lamp->bones[1].name, "Head") && lamp->bones[1].parent == 0 && lamp->bones[1].world[7] == 1);
    CHECK(lamp->material_count == 2);
    const MkwVkMapMaterial *body = &lamp->materials[0], *glass = &lamp->materials[1];
    /* the three emission facts are kept apart */
    CHECK(!strcmp(body->name, "Mat_Body") && body->blend == HOS_BLEND_OPAQUE && body->emission_option == 1 && body->by_option && body->by_map && body->by_values);
    CHECK(body->emission_map_count == 1 && !strcmp(body->emission_maps[0].name, "_ec0") && !strcmp(body->emission_maps[0].texture, "Tex_Body_em"));
    CHECK(body->value_count == 3 && body->values[0].nondefault && !body->values[1].nondefault && !body->values[2].nondefault && body->values[0].f[0] == 4 && body->values[1].count == 4);
    CHECK(body->option_count == 2 && !strcmp(body->options[0].key, "ns_enable_emission") && !strcmp(body->options[1].value, "3"));   /* (the third option does not say emission) */
    CHECK(glass->blend == HOS_BLEND_BLENDED && glass->emission_option == -1 && !glass->by_option && !glass->by_map && !glass->by_values && !glass->emission_maps && !glass->values);
    /* (version 43) the classes, the emission flag and the node split come with the facts */
    CHECK(body->material_class == 7 && body->emissive == 1 && glass->emissive == 0);
    CHECK(!strcmp(lamp->shapes[0].node, "Stub") && lamp->shapes[0].node_generic == 0);
    CHECK(m->object_model[0] >= 0 && s->pub.objects[0].object_class == 3);
    /* nothing points into the readers' tables: they are overwritten */
    bones[0].name = bones[1].name = "XXXX";
    CHECK(!strcmp(lamp->bones[1].name, "Head"));
    bones[0].name = "Root", bones[1].name = "Head";
    mapsnap_free(s);
}

static void lighting_part(void) {
    MapSnap *s = build(1);
    const MkwVkMapLighting *l = s->pub.lighting;
    CHECK(l && !strcmp(l->reason, "") && l->failures == 2);
    /* placed */
    CHECK(l->placed_count == 2 && !strcmp(l->placed[0].group, "GroupA") && !strcmp(l->placed[0].key, "Lamp_01") && l->placed[0].kind == HOS_LIGHT_SPOT);
    CHECK(l->placed[0].has_direction && near(l->placed[0].direction[1], 0) && near(l->placed[0].direction[2], 1) && l->placed[0].position[1] == 3);   /* (latitude 90: (0, -cos, sin) = (0, 0, 1)) */
    CHECK(l->placed[0].p.has == (HOS_LP_COLOR | HOS_LP_INTENSITY | HOS_LP_INNER | HOS_LP_OUTER | HOS_LP_ATTENUATION) && l->placed[0].p.found && l->placed[0].p.intensity == 20);
    CHECK(l->placed[0].p.attenuation_distance == 9 && !strcmp(l->placed[0].p.file, "Light/Spot_A.bgyml") && !strcmp(l->placed[0].p.name, "SpotA"));
    CHECK(!l->placed[1].has_direction && l->placed[1].kind == HOS_LIGHT_POINT && !l->placed[1].p.found);
    /* the rig: Lamp (A1) and Lamp2 (A2) are different actors: rigs 0 and 2 name "Lamp", so only A1; rig 1 is the instance 0xC3 (a Rock) */
    CHECK(l->rig_count == 4);
    uint32_t on_lamp = 0, on_rock = 0;
    for (uint32_t i = 0; i < l->rig_count; i++) on_lamp += l->rig[i].object == 0, on_rock += l->rig[i].object == 2;
    CHECK(on_lamp == 3 && on_rock == 1);
    const MkwVkMapRigLight *point = &l->rig[0], *spot = &l->rig[1];
    CHECK(!strcmp(point->key, "actor:Lamp") && !strcmp(point->bone, "Head") && !strcmp(point->bone_found, "Head") && point->slot == 0 && point->has_bone_pose && point->exact);
    CHECK(point->bone_world[7] == 1 && point->p.offset[0] == 0.5f && point->p.intensity == 4 && (point->p.has & HOS_LP_OFFSET));
    CHECK(spot->slot == 1 && spot->has_direction && near(spot->direction[0], 0) && near(spot->direction[1], -1) && near(spot->direction[2], 0));   /* (latitude 0, longitude 90: (0, -1, 0): the longitude is not used) */
    const MkwVkMapRigLight *prefix = &l->rig[2];
    CHECK(prefix->slot == 2 && !strcmp(prefix->bone, "Hea") && !strcmp(prefix->bone_found, "Head") && prefix->has_bone_pose && !prefix->exact);
    const MkwVkMapRigLight *rock = &l->rig[3];
    CHECK(rock->object == 2 && !strcmp(rock->key, "instance:00000000000000c3") && !rock->has_bone_pose && !rock->bone[0] && !rock->p.found);
    /* baked */
    CHECK(l->baked_count[0] == 1 && l->baked_count[1] == 2 && l->baked_count[2] == 1);
    CHECK(l->baked[0][0].position[2] == 3 && l->baked[0][0].radius == 0.3f && l->baked[0][0].n == 7);
    CHECK(l->baked[1][1].position[0] == 4 && l->baked[1][1].inner_angle == 12 && l->baked[1][1].outer_angle == 45 && l->baked[1][1].kind == HOS_BAKED_SPOT && l->baked[1][0].position[0] == 0);
    CHECK(l->baked[2][0].extent[0] == 2 && l->baked[2][0].extent[1] == 1 && l->baked[2][0].weight == 0.5f && l->baked[2][0].axis_v[2] == 1 && l->baked[2][0].raw[12] == 2);
    /* the environment */
    CHECK(!strcmp(l->env_set, "SetA") && !strcmp(l->world, "WorldA") && l->has_main_light && l->main_light_azimuth == 120 && l->main_light_elevation == 35);
    CHECK(l->env_light_count == 2 && l->env_lights[0].kind == SL_ENV_DIRECTIONAL && l->env_lights[0].has_direction && l->env_lights[0].direction[1] == -1 && l->env_lights[0].intensity == 2.5f &&
          l->env_lights[0].color_a[1] == 0.9f && l->env_lights[0].enable == 1 && l->env_lights[1].kind == SL_ENV_HEMISPHERE && !l->env_lights[1].has_direction);
    CHECK(l->slot_count == 2 && l->slots[0].slot == HOS_SLOT_DEFAULT && !l->slots[0].is_table && l->slots[0].has_palette && !strcmp(l->slots[0].palette.name, "Pal_Day") &&
          l->slots[0].palette.ambient_intensity == 0.4f && l->slots[0].palette.exposure == -1 && !strcmp(l->slots[0].condition, ""));
    CHECK(l->slots[1].is_table && !strcmp(l->slots[1].condition, "Cond_X") && l->slots[1].entry_count == 2 && !strcmp(l->slots[1].entries[0].name, "Sunrise") &&
          l->slots[1].entries[0].hour == 6 && l->slots[1].entries[0].minute == 30 && l->slots[1].entries[0].has_palette && l->slots[1].entries[0].palette.ambient_intensity == 0.4f);
    CHECK(!l->slots[1].entries[1].has_palette && l->slots[1].entries[1].hour == 22);
    /* the fog volumes and the light time tables */
    CHECK(l->fog_count == 1 && l->fog[0].hash == 0x77 && l->fog[0].scale[0] == 4 && !strcmp(l->fog[0].fog_params, "FogA") && l->fog[0].value_count == 2);
    CHECK(!strcmp(l->fog[0].values[0].key, "EnableFog1") && !strcmp(l->fog[0].values[0].value, "true") && !strcmp(l->fog[0].values[1].value, "0.25"));
    CHECK(l->light_time_count == 2 && !strcmp(l->light_times[1].entry, "Dusk") && l->light_times[1].hour == 20 && l->light_times[1].intensity == 2 && l->object_time_keys == 1);
    /* the snapshot is immutable: the readers' tables are overwritten, and it does not change */
    memset(placed, 0, sizeof placed), memset(env_lights, 0, sizeof env_lights);
    memset(rigs, 0, sizeof rigs);
    CHECK(!strcmp(l->placed[0].key, "Lamp_01") && l->env_lights[0].intensity == 2.5f && !strcmp(l->rig[0].key, "actor:Lamp"));
    mapsnap_free(s);
}

static void spot_direction(void) {
    float d[3];
    snaplight_spot_direction(0, 0, d);
    CHECK(near(d[0], 0) && near(d[1], -1) && near(d[2], 0));   /* confirmed: the light's own (0, -1, 0) at 0, 0 */
    snaplight_spot_direction(-90, 123, d);
    CHECK(near(d[0], 0) && near(d[1], 0) && near(d[2], -1));
    snaplight_spot_direction(30, 0, d);
    CHECK(near(d[1], -0.8660254f) && near(d[2], 0.5f));        /* provisional: (0, -cos lat, sin lat) */
}

static void failed_lighting(void) {
    MapSnap *s = build(0);
    const MkwVkMapLighting *l = s->pub.lighting;
    CHECK(l && !strcmp(l->reason, "no lighting files") && l->placed_count == 0 && l->rig_count == 0 && !l->placed && l->baked_count[2] == 0 && l->slot_count == 0 && l->fog_count == 0);
    CHECK(s->pub.models && s->pub.models->count == 2 && s->pub.count == 5);   /* (the rest is usable) */
    mapsnap_free(s);
    /* an unreadable reason of no text still says something */
    banc_table(), light_table();
    s = mapsnap_build();
    CHECK(mapsnap_add_models(s) && mapsnap_add_lighting(s, 0, "", 0) && s->pub.lighting->reason[0]);
    mapsnap_free(s);
}

static void objects_part(void) {
    MapSnap *s = build(1);
    const MkwVkMapObject *o = s->pub.objects;
    CHECK(s->pub.count == 5 && o[0].hash == 0xA1 && o[0].rotation[1] == 1.5f && o[1].list == HOS_MAP_DYNAMIC && o[1].scale[0] == 2 && !o[4].model_project && !strcmp(o[4].actor, ""));
    CHECK(!strcmp(s->pub.scene, "Test_Scene") && s->arena.bytes > 0 && s->arena.reserved >= s->arena.bytes);
    mapsnap_free(s);
    /* with no model reader at all the models part is empty and the lights still resolve: actors with no model */
    entry_n = 0;
    banc_table();
    for (int i = 0; i < 4; i++) actors[i].project = actors[i].model = NULL;
    entry_n = 5;
    light_table();
    s = mapsnap_build();
    CHECK(mapsnap_add_models(s) && s->pub.models->count == 0 && s->pub.models->failed == 0 && s->pub.models->object_model[0] == -1);
    CHECK(mapsnap_add_lighting(s, 1, "", 0) && s->pub.lighting->rig_count == 4 && !s->pub.lighting->rig[0].has_bone_pose && !s->pub.lighting->rig[0].bone_found[0]);
    mapsnap_free(s);
}

static void arena_part(void) {
    SnapArena a;
    memset(&a, 0, sizeof a);
    /* small pieces share a block; a large one has a block of its own and the head keeps its room; everything is zeroed and 8-aligned */
    char *first = snap_alloc(&a, 10);
    CHECK(first && ((uintptr_t)first & 7) == 0 && a.reserved <= sizeof(SnapBlock) + SNAP_BLOCK_BYTES);
    char *big = snap_alloc(&a, SNAP_BLOCK_BYTES * 3);
    CHECK(big && ((uintptr_t)big & 7) == 0);
    for (size_t i = 0; i < SNAP_BLOCK_BYTES * 3; i += 4093) CHECK(big[i] == 0);
    memset(big, 7, SNAP_BLOCK_BYTES * 3);
    char *second = snap_alloc(&a, 10);
    CHECK(second == first + 16 && second[0] == 0);   /* (the head's room was kept) */
    CHECK(!strcmp(snap_str(&a, "text"), "text") && !strcmp(snap_str(&a, NULL), ""));
    for (int i = 0; i < 20000; i++) CHECK(snap_alloc(&a, 24));   /* (many blocks) */
    CHECK(a.bytes > SNAP_BLOCK_BYTES * 3 && !a.failed);
    snap_arena_free(&a);
    CHECK(!a.head);
    /* the weight of a snapshot of a thousand objects with their lights is a number worth knowing: told, not asserted */
}

int main(void) {
    arena_part();
    objects_part();
    models_part();
    lighting_part();
    spot_direction();
    failed_lighting();
    puts("ok");
    return 0;
}
