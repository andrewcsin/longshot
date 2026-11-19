/* (longshot) The lighting the game itself ships for a scene, read from its files for the map editor (docs/map-data.md, "5. Lighting the
   game's artists authored"): the lights placed in the scene, the lights rigged to objects, the environment (its lights, the palettes
   and the time-of-day tables), the fog volumes placed in it and the baked light list. Every read is bounds-checked: a missing, cut or
   lying file gives a part that is empty (counted in SlCounts) or a failure with its reason, never a read past its end. A value the
   files do not give is 0 and its `has` bit is clear: the reader invents no default. Colours are linear RGBA as the files hold them,
   angles degrees, lengths metres, positions the game's world space (the same as the placements' Translate).

   One scene at a time, the table read-only until the next sl_load or sl_free, all of it for one thread (the one that calls banc_*): it
   reads the scene's settings and placements from host/oot_banc.h's table, so banc_load(scene) comes first. Strings are bytes (some names
   are Japanese UTF-8), valid until the next sl_load. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* ---- a light's parameters, from a setting file (with its $parent chain): the same struct for every kind of light */
#define SL_POINT 1
#define SL_SPOT 2
#define SL_AMPLIFIER 3

#define SL_HAS_COLOR 0x1u            /* Color {R,G,B,A} */
#define SL_HAS_TEMPERATURE 0x2u      /* ColorTemperature (Kelvin: the caller converts, with use_temperature) */
#define SL_HAS_USE_TEMPERATURE 0x4u  /* IsUseColorTemperature */
#define SL_HAS_INTENSITY 0x8u
#define SL_HAS_EXPOSURE 0x10u        /* IsEnableExposure */
#define SL_HAS_FLICKER 0x20u         /* IsEnableFlickering */
#define SL_HAS_FLICKER_SPEED 0x40u   /* FlickeringSpeed */
#define SL_HAS_FLICKER_RATE 0x80u    /* FlickeringIntensityRate */
#define SL_HAS_INNER 0x100u          /* InnerAngle */
#define SL_HAS_OUTER 0x200u          /* OuterAngle */
#define SL_HAS_RADIUS 0x400u         /* SourceRadius */
#define SL_HAS_ATTENUATION 0x800u    /* SourceAttenuationDistance */
#define SL_HAS_OFFSET 0x1000u        /* PositionOffset (a rig light) */
#define SL_HAS_LATLON 0x2000u        /* Latitude and Longitude (a rig light; a placed light has its own) */
#define SL_HAS_ENABLE 0x4000u        /* IsEnable */
#define SL_HAS_VOLUME_FOG 0x8000u    /* IsValidVolumeFog */
#define SL_HAS_TIME_TABLE 0x10000u   /* IsUseTimeTalbe (sic) */
#define SL_HAS_AMPLIFY 0x20000u      /* InitAmplifyCoef */
#define SL_HAS_SCALE 0x40000u        /* Scale */
#define SL_HAS_ROT 0x80000u          /* Rot */
#define SL_HAS_START_DIST 0x100000u  /* StartChangeDist */
#define SL_HAS_END_DIST 0x200000u    /* EndChangeDist (the scene's amplifier files spell it EndShangeDist) */

typedef struct {
    uint32_t has;               /* SL_HAS_*: which of the values below the files gave */
    const char *file;           /* the setting file as the placement or rig names it (RomFS path, ".bgyml"); "" when it names none */
    const char *name;           /* its Name; "" when it has none */
    int found;                  /* 1 when the file was read; 0 when it names none or is not there */
    float color[4];
    float color_temperature;    /* Kelvin */
    uint8_t use_temperature, enable_exposure, flicker, enable, volume_fog, use_time_table;
    float intensity;
    float flicker_speed, flicker_rate;
    float inner_angle, outer_angle;   /* degrees */
    float source_radius, attenuation_distance;
    float position_offset[3];   /* a rig light: on its bone, in the bone's space [I] */
    float latitude, longitude;  /* degrees */
    float amplify_coef;         /* an amplifier: a box that scales the lights inside it [I] */
    float scale[3], rot[3], start_dist[3], end_dist[3];
} SlLight;

/* ---- 1. the lights placed in the scene (LocationalLightScenePlacement, parents merged) */
#define SL_PLACED_LATLON 0x1u         /* Latitude and Longitude (degrees: a spot's direction [I], see sl_direction) */
#define SL_PLACED_DIRECT 0x2u         /* IsSetPositionDirect given */
#define SL_PLACED_VOLUME_FOG 0x4u     /* IsValidVolumeFog given */
#define SL_PLACED_KIND_FROM_FILE 0x8u /* LightType given; else the kind is the setting that is there (a point light, for all 32 without) */

typedef struct {
    const char *group, *name;     /* the identity: the group's name and the light's key in it. Names are the artists' own (Japanese in
                                     places), unique in the merged file, stable for one version of the files: a rename is a new light */
    uint32_t group_hash;          /* the group's Hash */
    uint8_t group_offset;         /* the group's EnableGroupOffset */
    uint32_t random_hash;         /* RandomHash (what it is for: not verified) */
    const char *search_hash;      /* SearchHash, the name a game object finds the light by ("" none) */
    uint32_t bake_type;           /* BakeType (MurmurHash3 of "Dynamic" where it is given), else 0 */
    uint8_t kind;                 /* SL_POINT, SL_SPOT, SL_AMPLIFIER, or 0 when the light names no setting */
    uint8_t settings_present;     /* bit (kind - 1) for each of the three settings the file names (a spot may also name a point one) */
    uint8_t flags;                /* SL_PLACED_* */
    uint8_t direct, volume_fog;
    float position[3];
    float latitude, longitude;
    SlLight light;                /* the setting of its kind */
} SlPlacedLight;

/* ---- 2. the lights rigged to objects (LocationalLightRigSettingList: Main and UI, each group file's LightRigSettingList) */
#define SL_RIG_NONE 0       /* no key: the entry hangs on a bone name alone (the UI's) */
#define SL_RIG_ACTOR 1      /* every instance of the actor (RefineType Actor) */
#define SL_RIG_INSTANCE 2   /* the one placement whose Hash it is (RefineType InstanceID) */

typedef struct {
    uint8_t key_kind;               /* SL_RIG_* */
    const char *actor;              /* the actor's name (Actor, "Work/Actor/<x>.engine__actor__ActorParam.gyml" -> <x>); "" when none */
    uint64_t instance_id;           /* InstanceID, 0 when none */
    const char *fmdb;               /* Fmdb, a model name, "" when none */
    const char *bone;               /* BonePrefix: a bone name of the actor's model when bone_exact, else a prefix of one */
    uint8_t bone_exact;             /* IsExactMatchBoneName (0 when not given) */
    uint8_t exclusive_bind, has_exclusive_bind;   /* IsEnableExclusiveBind */
    uint8_t list;                   /* 0: the Main list, 1: the UI list */
    const char *group_file;         /* the group file's name */
    uint8_t kind;                   /* LightType: SL_*, 0 when the entry gives none (the rule then is not known) */
    uint32_t refine_type;           /* RefineType as the file hashes it (0 none) */
    uint8_t has_slot[3];            /* the entry names a setting of this kind (index kind - 1) */
    uint32_t rig_hash[3];           /* ...RigHash of each */
    SlLight slot[3];                /* the settings (found == 0 for one that is not named or not there) */
    int scene_objects;              /* the placed objects of this scene it applies to */
} SlRig;

/* ---- generic parameter sets: a file's scalar values by their key path ("VolumeFogParams1.NearDensity"), $parent merged */
#define SL_V_BOOL 1     /* v[0] 0 or 1 */
#define SL_V_NUMBER 2   /* v[0] as a float; u its integer value for an s32, u32 or u64 (a hash, a count) */
#define SL_V_COLOR 3    /* v[0..3] R, G, B, A */
#define SL_V_VEC3 4     /* v[0..2] X, Y, Z */
#define SL_V_STRING 5   /* str */

typedef struct {
    const char *key;
    uint8_t kind;
    float v[4];
    uint64_t u;
    const char *str;
} SlValue;

typedef struct {
    const char *file;     /* where it came from ("" if it has none) */
    const char *name;     /* its Name, "" when it has none */
    int found;
    size_t count;
    const SlValue *values;
} SlParams;
/* The value named key, NULL when the file has none */
const SlValue *sl_param(const SlParams *p, const char *key);

/* ---- 3. the environment */
#define SL_ENV_DIRECTIONAL 1   /* DirectionalLightParam: Direction, DiffuseColor, BacksideColor, Intensity, Enable, Group, ViewCoordinate */
#define SL_ENV_HEMISPHERE 2    /* HemisphereLightParam: SkyColor, GroundColor, Direction, Intensity, Enable, Group */

typedef struct {
    uint8_t kind;      /* SL_ENV_* */
    SlParams params;
} SlEnvLight;

#define SL_PAL_ENV 1     /* ResEnvPalette: the ambient and the sky of one moment */
#define SL_PAL_FIXED 2   /* ResFixedEnvPalette: what an indoor or fixed place overwrites */
#define SL_PAL_AREA 3    /* ResEnvPaletteAreaUnique: what an area changes */

typedef struct {
    uint8_t kind;      /* SL_PAL_* */
    SlParams params;
} SlPalette;

/* The palette values that light a scene (a palette's summary): ambient, hemisphere, sun, fog, exposure, bloom. `has` says which. */
#define SL_PS_AMBIENT 0x1u
#define SL_PS_HEMI_TOP 0x2u
#define SL_PS_HEMI_BOTTOM 0x4u
#define SL_PS_HEMI_INTENSITY 0x8u
#define SL_PS_SUN_COLOR 0x10u
#define SL_PS_SUN_INTENSITY 0x20u
#define SL_PS_FOG_COLOR 0x40u
#define SL_PS_FOG_START 0x80u
#define SL_PS_FOG_END 0x100u
#define SL_PS_EXPOSURE 0x200u
#define SL_PS_BLOOM_INTENSITY 0x400u
#define SL_PS_BLOOM_THRESHOLD 0x800u
#define SL_PS_BG_DIF_COLOR 0x1000u
#define SL_PS_BG_DIF_INTENSITY 0x2000u
#define SL_PS_BG_DIF_TEMPERATURE 0x4000u
#define SL_PS_WHITE_BALANCE 0x8000u
typedef struct {
    uint32_t has;
    float ambient_intensity;                  /* AmbientIntensity */
    float hemi_top[4], hemi_bottom[4];        /* HemiLightColorTop, HemiLightColorBottom (the sky and the ground) */
    float hemi_intensity;                     /* HemiLightIntensity */
    float sun_color[4], sun_intensity;        /* SkySunColor, SkySunColorIntensity */
    float fog_color[4], fog_start, fog_end;   /* FogColor, FogStart, FogEnd */
    float exposure;                           /* ExposureValue */
    float bloom_intensity, bloom_threshold;   /* BloomIntensity, BloomThreshold */
    float bg_dif_color[4], bg_dif_intensity, bg_dif_temperature;   /* BgDifColor, BgDifIntensity, BgDifTemperature */
    float white_balance_temperature;          /* WhiteBalanceTemperature */
} SlPaletteSummary;
void sl_palette_summary(const SlParams *p, SlPaletteSummary *out);

typedef struct {
    const char *name;           /* the entry's Name ("Sunrise") */
    int hour, minute;           /* Hour, Min (0 when not given) */
    uint8_t has_minute;
    float blend_time;           /* BlendTime (seconds [I]) */
    const char *curve_type;     /* Curve.Type ("Hermit"), "" when none */
    float curve_max_x, curve_data[4];
    uint8_t has_curve, is_blend_curve;
    const char *palette_file;   /* EnvPalette as the table names it */
    int palette;                /* index into SlEnv.palettes, -1 when the palette is not there */
} SlTimeEntry;

typedef struct {
    SlParams params;            /* the table's own scalar values: MainLight_Azimuth, MainLight_Elevation, IsForceMainLight, ... */
    size_t entry_count;
    const SlTimeEntry *entries; /* in the file's order (the hours rise) */
} SlTimeTable;

#define SL_SLOT_DEFAULT 1    /* WorldParam.DefaultEnvPalette: a palette */
#define SL_SLOT_INDOOR 2     /* IndoorFixedEnvPalette: a fixed palette */
#define SL_SLOT_AREA 3       /* AreaUniquePalette: an area palette */
#define SL_SLOT_BLUESKY 4    /* BasePalette_Bluesky: a time table */
#define SL_SLOT_CLOUDY 5     /* BasePalette_Cloudy: a time table */

typedef struct {
    uint8_t slot;            /* SL_SLOT_* */
    const char *condition;   /* the game data condition (ConditionEnvTimePalette[].GameDataCondition) under which it replaces the base; NULL for the base */
    const char *file;        /* the file the world names */
    int index;               /* into SlEnv.palettes (slots 1 to 3) or SlEnv.tables (4, 5); -1 when not there */
} SlSlot;

typedef struct {
    const char *env_set;            /* EnvSetName */
    SlParams env_set_params;        /* the EnvSetParam file's strings (the files its parts are) */
    size_t light_count;
    const SlEnvLight *lights;       /* the lights of the set's EnvObj files, in the files' order */
    int env_objects_skipped;        /* EnvObj entries that are neither (projectors) */
    const char *world;              /* WorldMgrName as the scene names it */
    SlParams world_params;          /* WorldParam's scalars: MainLightAzimuth, MainLightElevation, SunriseHoure, IsSolarMotion, ... */
    size_t slot_count;
    const SlSlot *slots;
    size_t palette_count;
    const SlPalette *palettes;
    size_t table_count;
    const SlTimeTable *tables;
} SlEnv;

/* ---- 4. the fog volumes placed in the scene (the actor VolumeFogArea) */
typedef struct {
    uint64_t hash;                      /* the placement's Hash */
    uint8_t list;                       /* 0 static, 1 dynamic */
    float translate[3], rotate[3], scale[3];   /* the volume's box [I] */
    uint8_t has;                        /* bit 0 Translate, 1 Rotate, 2 Scale (banc's BANC_HAS_*) */
    const char *fog_params;             /* Dynamic.FogParams: the file's name */
    const SlParams *params;             /* VolumeFogAreaParam/<name>: Fog1Params.*, Fog2Params.*, NoiseParams.*, EnableFog1, ... NULL when not there */
} SlFogVolume;

/* ---- 5. the baked light list (Bake/Light/<Scene>.bklight.zs) */
#define SL_BAKED_POINT 0   /* 28 bytes, 7 floats */
#define SL_BAKED_SPOT 1    /* 52 bytes, 13 floats */
#define SL_BAKED_RECT 2    /* 60 bytes, 15 floats */

typedef struct {
    uint8_t kind;
    uint8_t n;         /* floats used in raw: 7, 13 or 15 */
    float raw[15];     /* the record's floats in the file's order */
} SlBaked;

/* The best-supported reading of a record (docs/map-data.md, "The baked light list", says how sure each field is) */
typedef struct {
    uint8_t kind;
    float position[3];         /* floats 0-2 (all three kinds) */
    float direction[3];        /* a spot's axis (floats 3-5); a rectangle's normal, axis_u x axis_v; a point: 0 */
    float color[3];            /* colour times intensity as stored: a point 3-5, a spot 6-8, a rectangle 9-11 (the blue goes slightly negative) */
    float inner_angle, outer_angle;   /* a spot: floats 9 and 10, degrees */
    float radius;              /* a point: float 6; a spot: float 12 (a source radius) */
    float axis_u[3], axis_v[3];       /* a rectangle: floats 3-5 and 6-8, unit and at a right angle */
    float extent[2];           /* a rectangle: floats 12 and 13, along axis_u and axis_v (whether half or whole is not known) */
    float weight;              /* a rectangle: float 14 (0.01 to 1); not known */
} SlBakedReading;
void sl_baked_reading(const SlBaked *b, SlBakedReading *out);

/* ---- the table */
typedef struct {
    int placed_files;          /* placement files read (the scene's, and its $parent chain) */
    int placed;                /* lights placed */
    int placed_unresolved;     /* of them naming a setting file that is not there */
    int rig_entries, rig_main; /* all, and of the Main list */
    int rig_actor_found;       /* of the entries whose actor (or whose instance's actor) is known: a pack for the actor, or a placement for the hash */
    int rig_unresolved;        /* setting files named and not there */
    int palettes, tables, slots, env_lights;
    int fog_volumes, fog_unresolved;
    int baked[3];
    int missing_parents;       /* a $parent that is not there (the chain ends before it) */
    int env_set_missing;       /* 1 when the EnvSetName names a file that is not there (not a failure: 24 scenes of the game do) */
    int failures;              /* parts that could not be read at all */
    int time_tables;           /* LightTimeTableList tables */
} SlCounts;

/* Reads the scene's lighting (banc_load(scene) first: its settings and placements are used). 1 with the counts (a part may be missing:
   its count is 0 and failures says how many), 0 with the reason and nothing held */
int sl_load(const char *scene, SlCounts *counts, char *why, size_t cap);
void sl_free(void);
const char *sl_scene(void);

size_t sl_placed_count(void);
const SlPlacedLight *sl_placed(size_t i);                /* NULL beyond the end; in the files' order */
/* The direction a placed or rig light's Latitude (degrees above the horizontal, negative below) and Longitude (degrees about the up axis)
   make, as a unit vector in the world's Y-up space: (cos(lat) sin(lon), sin(lat), cos(lat) cos(lon)). The convention is an inference [I]
   that no file confirms: it is here so every caller makes the same guess, and one place to correct. */
void sl_direction(float latitude, float longitude, float out[3]);

size_t sl_rig_count(void);
const SlRig *sl_rig(size_t i);
/* The rig entries that apply to the placed object with this Hash: an Actor entry for its actor, an InstanceID entry for its Hash. Their
   indices into out (at most cap), and how many there are in all */
size_t sl_rig_for_object(uint64_t hash, size_t *out, size_t cap);

const SlEnv *sl_env(void);

size_t sl_fog_count(void);
const SlFogVolume *sl_fog(size_t i);

size_t sl_baked_count(int kind);                         /* SL_BAKED_* */
const SlBaked *sl_baked(int kind, size_t i);             /* NULL beyond the end; in the file's order */

/* LightTimeTableList (System/GameGraphics): named tables of Hour, Color, Intensity that a rig light with use_time_table follows; the
   placed object's Dynamic.GameModelController_LightTimeTableParamKey names one */
typedef struct {
    const char *name;
    int hour;
    float color[4], intensity;
    const char *entry_name;
} SlLightTime;
typedef struct {
    const char *name;
    size_t count;
    const SlLightTime *entries;
} SlLightTimeTable;
size_t sl_light_time_table_count(void);
const SlLightTimeTable *sl_light_time_table(size_t i);
/* The table key the placed object with this Hash names ("" none) */
const char *sl_object_time_key(uint64_t hash);
