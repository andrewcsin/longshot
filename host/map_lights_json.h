/* (longshot) The map editor's per-scene file for the host's C code (HOS_MAP_LIGHTS; docs/map-data.md, section 8): the lights the user made,
   the changes to the lights the game ships and the scene's ambient, read by the editor's own reader (gpu/vk/map_editor_file.h, one
   definition of the format) in host/map_lights_json.cpp and handed over as plain structs. Nothing here reads a file or the game. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ML_KIND_POINT 0
#define ML_KIND_SPOT 1
#define ML_KIND_RECT 2

typedef struct {
    char id[48];
    int kind;              /* ML_KIND_* */
    int enabled;
    int world;             /* 1: fixed to the world; 0: to the placed object `object` */
    uint64_t object;
    char bone[128];        /* the object's bone ("" for none) */
    float position[3];     /* in the anchor's frame, metres */
    float direction[3];
    float color[3];        /* linear RGB */
    float intensity, range, radius, inner, outer;   /* a cone's angles in degrees */
} MlLight;

#define ML_SRC_PLACED 0
#define ML_SRC_RIG 1
#define ML_SRC_BAKED 2

#define ML_SET_POSITION 1u
#define ML_SET_DIRECTION 2u
#define ML_SET_COLOR 4u
#define ML_SET_INTENSITY 8u
#define ML_SET_RANGE 16u
#define ML_SET_RADIUS 32u
#define ML_SET_INNER 64u
#define ML_SET_OUTER 128u

typedef struct {
    int source;            /* ML_SRC_* */
    char group[128], key[192], bone[128];   /* placed: group and key; rig: key ("actor:<name>" or "instance:<hash>") and bone; baked: none */
    int slot;              /* rig: 0 point, 1 spot, 2 amplifier */
    int disabled;
    unsigned set;          /* ML_SET_*: which of the values below the user changed */
    float position[3], direction[3], color[3];
    float intensity, range, radius, inner, outer;
} MlOverride;

#define ML_AMBIENT_PALETTE 0   /* the game's own: nothing to feed */
#define ML_AMBIENT_FIXED 1
#define ML_AMBIENT_SKY 2

typedef struct {
    int mode;
    float top[3], bottom[3];   /* the hemisphere's two colours, linear RGB */
    float intensity;
} MlAmbient;

/* A material made emissive (or not): for one placed object (its hash) or every object of an actor; the strength is a factor of the shipped one */
typedef struct {
    char material[96];
    uint64_t object;       /* a placed object's hash, 0 for an actor's */
    char actor[96];
    int enabled;
    float strength;
} MlEmissive;

typedef struct {
    MlLight *lights;
    size_t nlights;
    MlOverride *overrides;
    size_t noverrides;
    MlEmissive *emissive;
    size_t nemissive;
    MlAmbient ambient;
} MlSceneEdits;

/* The text of a scene's file (n bytes) as the editor's reader takes it. 1 with *out filled (free it with ml_json_free); 0 with why saying
   where and what (the editor's own message), or that an identifier is longer than the structs hold, or out of memory. Any bytes are safe */
int ml_json_parse(const char *text, size_t n, MlSceneEdits *out, char *why, size_t why_cap);
void ml_json_free(MlSceneEdits *e);

#ifdef __cplusplus
}
#endif
