/* The shader translator's inputs (its body: gpu/vk/vk_shader.cpp, over Eden's recompiler in gpu/vk/eden): what it is told
   of the GPU once, what it is told of each program, and the questions it asks of the draw while it runs. Plain C, laid out
   with no padding, for both renderers: the C++ one fills them itself (vk_translate.h), the Rust one through the C interface
   (lsr.h). In the translator's stamp (builder/crates/build-compile/src/generated/shader_stamp.rs): every program is
   translated from these types.
   Booleans are 0 or 1; Vulkan's numbers are Vulkan's own (VkShaderStageFlags, VkShaderFloatControlsIndependence). */
#ifndef LSR_TYPES_H
#define LSR_TYPES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How the device runs a matrix multiply (the console's HMMA.16816.F16, lowered to HMMA_nx2 where native_mma is 1): the
   path the caller chose for its device and the device facts it needs. NONE: no multiply is lowered (such a program is
   refused). SOFTWARE: a shader function on subgroup operations, in one of its forms. COOP_16X8X16: one
   OpCooperativeMatrixMulAddKHR on 16x8x16 f16 cooperative matrices, each lane's elements in the device's order.
   COOP_16X16X16: 16x16x16 f16 cooperative matrices through workgroup-memory tiles (where 16x8x16 is not offered) */
typedef enum LsrMmaPath { LSR_MMA_NONE = 0, LSR_MMA_SOFTWARE = 1, LSR_MMA_COOP_16X8X16 = 2, LSR_MMA_COOP_16X16X16 = 3 } LsrMmaPath;
/* The software forms: the steps in a loop; written out with integer f16 rounding; written out with the GPU's f16 conversion;
   that with f16 pair dot products into f32 (OpFDot2MixAcc32VALVE: VK_VALVE_shader_mixed_float_dot_product) */
typedef enum LsrMmaForm {
    LSR_MMA_FORM_LOOP = 0, LSR_MMA_FORM_UNROLLED = 1, LSR_MMA_FORM_UNROLLED_F16 = 2, LSR_MMA_FORM_DOT2 = 3
} LsrMmaForm;
typedef struct LsrMma {
    uint32_t path;            /* LsrMmaPath: LSR_MMA_NONE exactly when native_mma is 0 */
    uint32_t form;            /* SOFTWARE: LsrMmaForm; else 0 */
    uint32_t shared_memory;   /* maxComputeSharedMemorySize: the bound a program's own workgroup memory and the tiles fit */
    uint8_t full_subgroups;   /* computeFullSubgroups: a compute workgroup's subgroups can be asked to be full */
    uint8_t quad;             /* SOFTWARE, not the loop: A through quad broadcasts (quad operations in every stage) */
    uint8_t stage_b;          /* SOFTWARE, not the loop: B through a workgroup-memory tile a subgroup (full subgroups) */
    uint8_t fast, fused;      /* COOP_16X16X16: one K=16 multiply, not two K=8 halves rounded between; N pairs fused */
    uint8_t order_a[8];       /* COOP_16X8X16: element e of the console's A fragment is the device's element order_a[e] */
    uint8_t order_b[4], order_c[4];   /* (and B's, C's and D's); 0, 1, 2, ... on every other path */
    uint8_t reserved[7];      /* 0 */
} LsrMma;

/* What the translator is told of the GPU (vk_shader.cpp make_profile, host_info, translator_stamp): the device's answers,
   and the rules of device_policy.h the translation follows. Given once (lsr::init, LsrApi.init) */
typedef struct LsrCaps {
    uint64_t storage_align;           /* where a storage buffer binding starts: minStorageBufferOffsetAlignment, at least 16 */
    uint32_t denorm_independence;     /* VkPhysicalDeviceFloatControlsProperties: denormBehaviorIndependence */
    uint32_t rounding_independence;   /* roundingModeIndependence */
    uint32_t subgroup_stages;         /* subgroupSupportedStages */
    uint32_t sg32_stages;             /* the stages the renderer runs at 32 lanes when asked (its pipelines' pin_subgroup) */
    uint32_t subgroup_max;            /* maxSubgroupSize */
    uint32_t max_workgroup_subgroups; /* maxComputeWorkgroupSubgroups */
    uint32_t max_stage_sampled_images, max_stage_samplers, max_stage_resources;   /* maxPerStageDescriptor*, maxPerStageResources */
    uint32_t max_set_sampled_images, max_set_samplers;                            /* maxDescriptorSet* */
    uint8_t denorm_preserve_f32, denorm_flush_f32;                   /* shaderDenormPreserveFloat32, shaderDenormFlushToZeroFloat32 */
    uint8_t signed_zero_inf_nan_f16, signed_zero_inf_nan_f32;        /* shaderSignedZeroInfNanPreserveFloat16, 32 */
    uint8_t float16;                  /* shaderFloat16 */
    uint8_t int64_atomics;            /* shaderBufferInt64Atomics */
    uint8_t float32_atomic_add;       /* shaderBufferFloat32AtomicAdd (VK_EXT_shader_atomic_float) */
    uint8_t sampled_image_nonuniform; /* shaderSampledImageArrayNonUniformIndexing */
    uint8_t storage_image_nonuniform, uniform_texel_nonuniform, storage_texel_nonuniform;   /* the other three of Vulkan 1.2 */
    uint8_t native_mma;               /* matrix multiplies are lowered (HMMA_nx2): mma.path says how the device runs them */
    uint8_t mesh_shader;              /* VK_EXT_mesh_shader */
    uint8_t mesh_fallback, task_mesh_fallback, mesh_only_fallback;   /* task and mesh programs as compute shaders: where */
    uint8_t mesh_num_workgroups;      /* native mesh shaders keep NumWorkgroups live (RADV before 26.2.5 needs it) */
    /* device_policy.h's rules for the translation: a subgroup may be wider than 32 lanes, fragment shuffles through
       broadcasts, gathers nudged by 1/512 of a texel, matrix programs run slowly here (so a compute program with a matrix
       multiply is left out unless its request wants it, LSR_SLOW_MATRIX), and the driver miscompiles some programs'
       128-bit global loads under DontInline (NVIDIA's), so a program a request names (LSR_INLINE_GLOBAL_LOADS) has them
       inlined */
    uint8_t warp64, frag_shuffle_fallback, gather_offset;
    uint8_t matrix_runs_slowly, inline_global_loads;
    uint8_t depth_minus_w;            /* the host's depth mode at the start, what a store of translations is made for (the
                                         stamp); each request says the mode it is translated in (LSR_DEPTH_MINUS_W) */
    /* (LsrApi version 7) Where global loads (addresses no constant bank ties to a storage buffer) find guest memory, in
       every stage whose program asks for the table's address (LSR_PUSH_GUEST_PAGES). 0: the bound storage buffers are
       searched; a compute stage, and a vertex or fragment stage without the render area, then looks a miss up in the
       table, and a native task or mesh stage never reads it. 1: loads through the table alone, native task and mesh
       stages too; stores and atomics still search, but for narrow compare-and-swap stores. Process-wide in effect, as mma below: lsr::init sets Eden's global
       (mma_layout.h graphics_table_loads) from it, and the global is what translations read (the C++ renderer lowers it
       to 0 later where it has no table) */
    uint8_t table_loads;
    /* (LsrApi version 8) The colour NaN guard: a float colour output's NaN is written as 0 and the rest clamped to
       +-1e30, by the emitter and by GuardFragmentOutputs, so one NaN texel does not spread through the frame's later
       passes (bloom, blur, exposure). The C++ renderer has it on for every card (RX_VK_NAN_GUARD=0: off). 0 or 1.
       Process-wide in effect, as table_loads: lsr::init sets Eden's global (mma_layout.h frag_nan_guard) from it */
    uint8_t nan_guard;
    uint8_t reserved[3];              /* 0 */
    /* How the device multiplies (LsrApi version 4). Process-wide in effect, as the rest: Eden keeps it in globals
       (mma_layout.h), which lsr::init sets from this */
    LsrMma mma;
} LsrCaps;

/* What a program is: its kind and what changes its translation besides its stages (vk_shader.cpp translate) */
typedef enum LsrKind { LSR_GRAPHICS = 0, LSR_COMPUTE = 1, LSR_MESH = 2 } LsrKind;
enum {
    LSR_SCENE_TONEMAP = 1,   /* the fragment stage's scene tone map is PsychoV35 (scene_tonemap_pass.h) */
    LSR_MESH_FALLBACK = 2,   /* LSR_MESH: task and mesh stages as compute shaders, with a generated vertex stage */
    LSR_DEPTH_MINUS_W = 4,   /* the host's depth mode now: NVN's -1..1 depth converted in the vertex (and mesh) stage */
    /* LSR_COMPUTE: a program whose matrix multiplies run slowly on this device (in software, or where the device's policy
       says matrix programs run slowly, LsrCaps.matrix_runs_slowly, and the 16x16x16 tiles do not take it) is translated all the
       same with LSR_SLOW_MATRIX, and left out (LSR_LEFT_OUT) without it: which such programs a game cannot do without is
       the caller's knowledge. Without f16, every program with a matrix multiply is left out whatever the flags */
    LSR_SLOW_MATRIX = 8,
    /* The caller decided the game's choices for this program, LSR_SLOW_MATRIX and LSR_INLINE_GLOBAL_LOADS; a request
       without it gets the translator's transitional defaults for both (the C++ renderer's lists), until every caller
       decides (then a request without it means neither, and the bit goes) */
    LSR_GAME_DECIDED = 16,
    /* LSR_GRAPHICS: the vertex stage's 128-bit global loads inlined, where the driver needs it (LsrCaps.inline_global_loads):
       its compiler miscompiles them under DontInline in programs the game knows, which it names here */
    LSR_INLINE_GLOBAL_LOADS = 32,
};
typedef struct LsrRequest {
    uint64_t key;            /* the program's key: named in log lines and by the switches that pick programs by key */
    uint32_t kind;           /* LsrKind */
    uint32_t flags;          /* LSR_SCENE_TONEMAP, LSR_MESH_FALLBACK, LSR_DEPTH_MINUS_W, LSR_SLOW_MATRIX, LSR_GAME_DECIDED,
                                LSR_INLINE_GLOBAL_LOADS; no other bit */
    uint32_t ssbo_base, ssbo_count, layout_end;   /* LSR_COMPUTE: c0's storage buffer table (count 0: none found; at
                                                     most 255, a byte of the control section) */
    uint8_t color_types[8];  /* LsrAttributeType of each colour target */
    uint8_t input_types[16]; /* LsrAttributeType of each generic vertex input */
    uint8_t reserved[4];     /* 0 */
} LsrRequest;

/* Eden's numbers (shader_recompiler/runtime_info.h AttributeType, shader_info.h TextureType) */
typedef enum LsrAttributeType {
    LSR_ATTRIBUTE_FLOAT = 0, LSR_ATTRIBUTE_SINT = 1, LSR_ATTRIBUTE_UINT = 2, LSR_ATTRIBUTE_SSCALED = 3,
    LSR_ATTRIBUTE_USCALED = 4, LSR_ATTRIBUTE_DISABLED = 5
} LsrAttributeType;
typedef enum LsrTextureType {
    LSR_TEXTURE_1D = 0, LSR_TEXTURE_1D_ARRAY = 1, LSR_TEXTURE_2D = 2, LSR_TEXTURE_2D_ARRAY = 3, LSR_TEXTURE_3D = 4,
    LSR_TEXTURE_CUBE = 5, LSR_TEXTURE_CUBE_ARRAY = 6, LSR_TEXTURE_BUFFER = 7, LSR_TEXTURE_2D_RECT = 8
} LsrTextureType;

/* The questions a translation asks of the draw, each told the NVN stage that asks (0 vertex, 1 fragment, 5 compute, 6 task,
   7 mesh). Called on the translating thread, during the translation only. read_cbuf: a word of constant bank 0 or 2..18
   (bank 1 is the program's own); texture_type: the LsrTextureType of the texture a handle names; texture_is_integer: whether
   its format is integer; cbuf_is_storage_pointer: whether the 8 bytes at bank+offset are a storage buffer's address now
   (asked once per word a translation) */
typedef struct LsrEnv {
    void *ctx;
    uint32_t (*read_cbuf)(void *ctx, uint32_t nvn_stage, uint32_t bank, uint32_t offset);
    uint32_t (*texture_type)(void *ctx, uint32_t nvn_stage, uint32_t handle);
    uint32_t (*texture_is_integer)(void *ctx, uint32_t nvn_stage, uint32_t handle);
    uint32_t (*cbuf_is_storage_pointer)(void *ctx, uint32_t nvn_stage, uint32_t bank, uint32_t offset);
} LsrEnv;

/* Whether a stage runs at 32 lanes, the subgroup the guest's warp is (one rule for the translator's profiles and the C++
   renderer's pipelines, vk_internal.h pins_32): a stage the renderer pins, and a workgroup 32-lane subgroups can cover */
static inline int lsr_pins_32(uint32_t sg32_stages, uint32_t max_workgroup_subgroups, uint32_t stage, uint64_t invocations) {
    const uint32_t workgroup = 0x20u | 0x40u | 0x80u;   /* VK_SHADER_STAGE_COMPUTE_BIT, TASK_BIT_EXT, MESH_BIT_EXT */
    if (!(sg32_stages & stage)) return 0;
    return !(stage & workgroup) || invocations <= 32ull * max_workgroup_subgroups;
}

#ifdef __cplusplus
}
#endif

#endif
