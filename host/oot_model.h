/* (longshot) The facts of a model file for the map editor: host/oot_banc.h hands out a model project name and a model name,
   Model/<project>.<model>.bfres.zs is the file (mods first, then the RomFS: host/oot_romfs.h). What the file holds is in
   docs/map-data.md, "The model file": its shapes (meshes) with their materials, bones and bounds, the materials with their
   samplers, textures, emission entries, render settings and shader options, and the skeleton with its rest pose and its matrix
   palette. No vertex or index data is read: counts, bounds and names only.

   Every read is checked against the file's size (offsets, counts, names, the dictionaries, the external string table): a short,
   cut or lying file gives a failure with its reason and nothing held, never a read past its end. A loaded model is a copy:
   nothing in it points into the file, and it is read-only until model_free. The functions are for one thread (a worker's: the
   shared string table and the zstd dictionary are loaded on first use and kept until model_cache_free). */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* A box as the file stores it: the centre and the half size (extent) along each axis */
typedef struct {
    float center[3], extent[3];
} ModelBox;

#define MODEL_SHAPE_MESHLETS 1   /* ModelShape.flags: the shape is drawn from meshlets (its index data is not counted here) */

typedef struct {
    const char *name;
    uint32_t flags;               /* MODEL_SHAPE_* */
    int material;                 /* index into the model's materials */
    int bone;                     /* the bone an unskinned shape hangs on (its vertices are in that bone's space) */
    int influences;               /* bones that act on a vertex: 0 not skinned (bone), 1 rigid, 2 and more smooth */
    uint32_t vertex_count;        /* of the vertex buffer the shape uses (that buffer may be shared with other shapes) */
    uint32_t index_count;         /* level of detail 0 (0 for a meshlet shape) */
    int lod_count;                /* levels of detail (0 for a meshlet shape) */
    const uint32_t *lod_index_counts;   /* lod_count entries, or NULL */
    int skin_count;               /* the shape's skin list: bone indices, the bones its vertices name by their own index */
    const uint16_t *skin_bones;   /* skin_count entries, or NULL */
    int has_box;                  /* the file stores bounds for the shape */
    ModelBox box;                 /* level of detail 0, the whole mesh. Unskinned: in the space of `bone`. Skinned: the model's */
    const ModelBox *lod_boxes;    /* the whole-mesh box of each level of detail (lod_count entries; a meshlet shape: 1), or NULL */
    int has_sphere;
    float sphere[4];              /* centre x, y, z and radius, in the same space as box */
} ModelShape;

typedef struct {
    const char *name;             /* the sampler's name in the material: "_a0", "_n0", "_ec0" ... */
    const char *texture;          /* the texture it names: Tex/<texture>.bntx.zs; "" when the file names none */
    int emission;                 /* 1 when the name is an emission map: [_]ec<n>, [_]em<n> or [_]e<n> */
} ModelSampler;

/* A shader parameter (the material's values, by name). Only the ones whose name says emission or glow are kept. */
#define MODEL_PARAM_BOOL 1
#define MODEL_PARAM_INT 2
#define MODEL_PARAM_UINT 3
#define MODEL_PARAM_FLOAT 4
#define MODEL_PARAM_OTHER 5       /* a matrix or another type the reader does not unpack: count is 0 */
typedef struct {
    const char *name;
    int kind;                     /* MODEL_PARAM_* */
    int count;                    /* 1 to 4 values */
    float f[4];                   /* MODEL_PARAM_FLOAT */
    int32_t i[4];                 /* MODEL_PARAM_BOOL, INT and UINT (the 32-bit words as they are) */
} ModelParam;

/* A shader option the material assigns and its value: "ns_enable_emission" = "1". A two-way option is a bit in the file, "0" or "1" here;
   the others are strings ("2", "300"). An option the material does not list is not here. */
typedef struct {
    const char *name;
    const char *value;
    int emission;                 /* 1 when the name says emission or glow */
} ModelOption;

/* A render info entry (the material's render state): "gsys_render_state_mode" = "opaque"; numbers as text, several values joined by spaces */
typedef struct {
    const char *name;
    const char *value;
} ModelRenderInfo;

#define MODEL_OPAQUE 0
#define MODEL_CUTOUT 1            /* alpha tested */
#define MODEL_BLENDED 2

typedef struct {
    const char *name;
    const char *archive;          /* the shader archive and its shading model ("Model" and "model" for 21,492 of 21,515 materials) */
    const char *shading_model;
    int sampler_count;
    const ModelSampler *samplers;
    int param_count;
    const ModelParam *params;     /* the emission or glow named ones */
    int option_count;
    const ModelOption *options;   /* all of them */
    int render_count;
    const ModelRenderInfo *render;   /* all of them */
    int blend;                    /* MODEL_*: from gsys_render_state_blend_mode, gsys_render_state_mode and gsys_alpha_test_enable (see model_material_blend) */
    int emission_samplers;        /* how many samplers are emission maps */
    int emission_option;          /* ns_enable_emission: -1 not listed, else its value (the file lists it as 1 and never as 0) */
} ModelMaterial;

typedef struct {
    const char *name;
    int parent;                   /* -1 none */
    int smooth_index;             /* the bone's place in the matrix palette as a smooth matrix, -1 none */
    int rigid_index;              /* ... as a rigid matrix (these come after the smooth ones), -1 none */
    uint32_t flags;
    float scale[3];
    float rotate[4];              /* the file's own form: Euler angles x, y, z in radians, w unused (model_euler), or a quaternion x, y, z, w */
    float translate[3];
    float world[12];              /* the rest pose in the model's space: a 3x4 matrix, row by row, the parent's times translate * rotate * scale */
} ModelBone;

typedef struct {
    int found;                    /* 0: the file stores no bounds for any shape */
    float min[3], max[3];         /* the model's space, rest pose */
    int shapes;                   /* how many shapes it is made of */
} ModelBounds;

typedef struct ModelFile ModelFile;

/* Model/<project>.<model>.bfres.zs, mods first. NULL with the reason in why (cap bytes) when it is not there or not a model file */
ModelFile *model_load(const char *project, const char *model, char *why, size_t cap);
/* The same for a model file already decoded (d, n bytes; it is not kept) */
ModelFile *model_load_bytes(const uint8_t *d, size_t n, char *why, size_t cap);
void model_free(ModelFile *m);
/* Frees what the loads share: the string table and the dictionary. The next load reads them again */
void model_cache_free(void);

const char *model_name(const ModelFile *m);        /* the model's name (the file's is "<project>.<name>") */
const char *model_file_name(const ModelFile *m);
int model_shape_count(const ModelFile *m);
const ModelShape *model_shape(const ModelFile *m, int i);          /* NULL beyond the end */
int model_material_count(const ModelFile *m);
const ModelMaterial *model_material(const ModelFile *m, int i);
int model_bone_count(const ModelFile *m);
const ModelBone *model_bone(const ModelFile *m, int i);
int model_euler(const ModelFile *m);               /* 1: the bones' rotations are Euler angles (x, y, z; applied z * y * x), 0: quaternions */
/* The matrix palette the shapes are skinned with: smooth matrices (palette index 0 to smooth - 1), then rigid ones. Entry k is the
   bone whose matrix it is. A shape's vertex names its skin_bones entry; that bone's smooth_index (smooth skinning) or rigid_index
   (one influence) is the palette index */
int model_palette_count(const ModelFile *m);
int model_palette_smooth(const ModelFile *m);
int model_palette_bone(const ModelFile *m, int k);   /* -1 beyond the end */
/* The inverse of a smooth matrix's rest pose, a 3x4 matrix row by row (model_bone world times it is the identity); NULL beyond the smooth ones */
const float *model_inverse_bind(const ModelFile *m, int k);
ModelBounds model_bounds(const ModelFile *m);

/* The value of a material's option, shader parameter or render info by name; NULL when it has none */
const char *model_material_option(const ModelMaterial *mat, const char *name);
const ModelParam *model_material_param(const ModelMaterial *mat, const char *name);
const char *model_material_render(const ModelMaterial *mat, const char *name);
/* 1 when a sampler name is an emission map */
int model_sampler_is_emission(const char *name);
