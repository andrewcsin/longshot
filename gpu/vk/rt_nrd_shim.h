/* The plain C interface of the Longshot denoiser plug-in (a shim DLL built outside this tree: docs/ray-tracing.md, Path-traced mode, the plug-in). It is ours, under this
 * tree's licence (GPL-3.0-or-later): no type, header or code of the library the shim links is in it, and nothing of that library is in this tree. The shim fills these
 * structs; the renderer (vk_rt_nrd.cpp) reads them and makes the Vulkan pipelines, images and descriptor writes itself, and records the dispatches. The text is the same as the
 * shim's own header (longshot_nrd.h in the shim's folder): LSNRD_ABI changes when one does. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define LSNRD_ABI 1u

/* the formats an image of the plug-in's pools has */
enum {
    LSNRD_FMT_NONE = 0,
    LSNRD_FMT_R8_UNORM, LSNRD_FMT_R8_SNORM, LSNRD_FMT_R8_UINT, LSNRD_FMT_R8_SINT,
    LSNRD_FMT_RG8_UNORM, LSNRD_FMT_RG8_SNORM, LSNRD_FMT_RG8_UINT, LSNRD_FMT_RG8_SINT,
    LSNRD_FMT_RGBA8_UNORM, LSNRD_FMT_RGBA8_SNORM, LSNRD_FMT_RGBA8_UINT, LSNRD_FMT_RGBA8_SINT,
    LSNRD_FMT_R16_UNORM, LSNRD_FMT_R16_SNORM, LSNRD_FMT_R16_UINT, LSNRD_FMT_R16_SINT, LSNRD_FMT_R16_SFLOAT,
    LSNRD_FMT_RG16_UNORM, LSNRD_FMT_RG16_SNORM, LSNRD_FMT_RG16_UINT, LSNRD_FMT_RG16_SINT, LSNRD_FMT_RG16_SFLOAT,
    LSNRD_FMT_RGBA16_UNORM, LSNRD_FMT_RGBA16_SNORM, LSNRD_FMT_RGBA16_UINT, LSNRD_FMT_RGBA16_SINT, LSNRD_FMT_RGBA16_SFLOAT,
    LSNRD_FMT_R32_UINT, LSNRD_FMT_R32_SINT, LSNRD_FMT_R32_SFLOAT,
    LSNRD_FMT_RG32_UINT, LSNRD_FMT_RG32_SINT, LSNRD_FMT_RG32_SFLOAT,
    LSNRD_FMT_RGBA32_UINT, LSNRD_FMT_RGBA32_SINT, LSNRD_FMT_RGBA32_SFLOAT,
    LSNRD_FMT_A2B10G10R10_UNORM, LSNRD_FMT_A2B10G10R10_UINT, LSNRD_FMT_B10G11R11_UFLOAT,
    LSNRD_FMT_COUNT
};

/* what a dispatch's resource is */
enum {
    LSNRD_RES_NONE = 0,
    LSNRD_RES_MOTION,            /* in: the surface's motion */
    LSNRD_RES_NORMAL_ROUGHNESS,  /* in: the world normal and the linear roughness (the encoding below) */
    LSNRD_RES_VIEW_Z,            /* in: the linear view depth */
    LSNRD_RES_DIFFUSE_IN,        /* in: the diffuse signal and its normalized hit distance */
    LSNRD_RES_SPECULAR_IN,       /* in: the specular signal and its normalized hit distance */
    LSNRD_RES_DIFFUSE_OUT,       /* out: the denoised diffuse signal */
    LSNRD_RES_SPECULAR_OUT,      /* out: the denoised specular signal */
    LSNRD_RES_VALIDATION_OUT,    /* out: the debug layer (RGBA8), only with frame.validation */
    LSNRD_RES_TRANSIENT,         /* the plug-in's own, may be reused after the frame's dispatches */
    LSNRD_RES_PERMANENT,         /* the plug-in's own, kept from frame to frame */
    LSNRD_RES_COUNT
};

typedef struct lsnrd_library_info {
    uint32_t abi;                              /* LSNRD_ABI the shim was made for */
    uint8_t nrd_major, nrd_minor, nrd_build, pad;
    uint32_t normal_encoding;                  /* the library's number for the normal's packing: 2 is the one the renderer writes (10, 10, 10 and 2 bits) */
    uint32_t roughness_encoding;               /* 1: the linear roughness as it is */
    uint32_t viewz_float32;                    /* 1: the view depth is read as a 32-bit float */
    char text[96];
} lsnrd_library_info;

typedef struct lsnrd_pipeline {
    const void* spirv;       /* the compute shader (SPIR-V), entry point "main" */
    uint64_t spirv_bytes;
    uint32_t textures;       /* the read-only images it reads (sampled), */
    uint32_t storages;       /* the images it writes */
    uint32_t has_constants;  /* it has a constant block */
    char name[64];
} lsnrd_pipeline;

typedef struct lsnrd_texture {
    uint32_t format;         /* LSNRD_FMT_ */
    uint32_t downsample;     /* the size is the picture's divided by this */
} lsnrd_texture;

typedef struct lsnrd_layout {
    uint32_t pipelines_n;
    const lsnrd_pipeline* pipelines;
    uint32_t permanent_n;
    const lsnrd_texture* permanent;
    uint32_t transient_n;
    const lsnrd_texture* transient;
    uint32_t constants_bytes;       /* the largest constant block of any dispatch */
    uint32_t samplers_n;            /* in the constants' set: 0 nearest clamp, 1 linear clamp, in this order */
    uint32_t sampler_binding;       /* the samplers' first binding in set `constants_set` */
    uint32_t constants_binding;     /* the constant block's binding there */
    uint32_t constants_set;         /* the set the samplers and the constant block are in */
    uint32_t resources_set;         /* the set the images are in */
    uint32_t texture_binding;       /* the first read-only image's binding (the n-th of a pipeline: + n) */
    uint32_t storage_binding;       /* the first written image's binding */
    uint32_t max_descriptors;       /* the most images a dispatch binds */
    uint32_t max_dispatches;        /* the most dispatches of a frame */
} lsnrd_layout;

typedef struct lsnrd_frame {
    float view_to_clip[16];         /* column major, the camera as drawn without its jitter; the matrices as the library asks (columns, a vector is a column) */
    float view_to_clip_prev[16];
    float world_to_view[16];
    float world_to_view_prev[16];
    float motion_scale[3];          /* mv = motion * scale */
    float jitter[2], jitter_prev[2];/* the camera's sub-pixel jitter in pixels */
    uint32_t width, height;
    float denoising_range;          /* a view depth beyond this is not denoised */
    float disocclusion_threshold;
    float time_delta_ms;            /* 0: the library keeps the time */
    uint32_t frame_index;
    uint32_t restart;               /* 1: forget the history */
    uint32_t validation;            /* 1: the debug layer */
} lsnrd_frame;

typedef struct lsnrd_settings {
    float hit_a, hit_b, hit_c;      /* the normalization of the hit distance: (a + |view z| * b) * lerp(c, 1, the roughness's curve) */
    uint32_t max_accumulated;       /* frames */
    uint32_t max_fast_accumulated;
    uint32_t max_stabilized;
    uint32_t history_fix_frames;
    float prepass_diffuse, prepass_specular;   /* pixels, 0 off */
    float min_blur, max_blur;       /* pixels */
    float min_hit_weight;
    uint32_t anti_firefly;
    uint32_t hit_reconstruction;    /* 0 off, 1: 3 x 3, 2: 5 x 5 (a pixel with no ray) */
    float responsive_roughness;     /* below this roughness the accumulation is short */
    float lobe_angle, roughness_fraction, plane_distance;
} lsnrd_settings;

typedef struct lsnrd_resource {
    uint32_t kind;                  /* LSNRD_RES_ */
    uint32_t index;                 /* in the pool for transient and permanent */
    uint32_t storage;               /* 0: read, 1: written */
} lsnrd_resource;

typedef struct lsnrd_dispatch {
    const char* name;
    uint32_t pipeline;
    uint32_t grid_w, grid_h;        /* groups */
    uint32_t resources_n;           /* the images of the pipeline in the order of its sets: first the read ones, then the written */
    const lsnrd_resource* resources;
    const uint8_t* constants;       /* the constant block */
    uint32_t constants_bytes;
} lsnrd_dispatch;

typedef struct lsnrd_instance lsnrd_instance;

/* all return 0 on success, else a positive code */
typedef uint32_t (*lsnrd_abi_fn)(void);
typedef int (*lsnrd_library_fn)(lsnrd_library_info*);
typedef int (*lsnrd_create_fn)(uint32_t width, uint32_t height, lsnrd_instance** out);
typedef void (*lsnrd_destroy_fn)(lsnrd_instance*);
typedef const lsnrd_layout* (*lsnrd_layout_fn)(const lsnrd_instance*);
typedef void (*lsnrd_defaults_fn)(lsnrd_frame*, lsnrd_settings*);
typedef int (*lsnrd_run_fn)(lsnrd_instance*, const lsnrd_frame*, const lsnrd_settings*, const lsnrd_dispatch** out, uint32_t* n);

#ifdef __cplusplus
}
#endif
