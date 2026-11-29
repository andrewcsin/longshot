/* The shader translator's C interface, for a renderer in another language (the Rust one being written): NVN2 stages to
   SPIR-V with Eden's recompiler, exported by longshot_vk.dll (gpu/vk/vk_lsr.cpp, over vk_translate.h). One export, lsr_api;
   the table only grows at its end, and LSR_API_VERSION goes up with each change to it or to what its entries do. Not in the
   translator's stamp: the C++ renderer translates through vk_translate.h, never through this table.

   Rules:
   - init once, before any other entry, and only by the renderer that runs: a renderer that may still decline to start must not
     call it (the C++ renderer started after it would refuse its own device and translate for this one's).
   - parse, translate, the facts and the frees on any thread, several at once. Each thread that translates keeps up to three
     pools of IR (8 MiB each at most) for its life: translate on a bounded set of threads. A callback must not translate: the
     translator keeps per-thread state for the translation it is in.
   - lsr_api serves every version from LSR_API_OLDEST up to its own (the table only grows at its end): read no further than
     yours. A version that changes a struct in place, not at its end, moves LSR_API_OLDEST to itself; one that takes a
     reserved byte whose 0 keeps the old meaning does not (caps_fault refused anything else there before).
   - The env's callbacks are called on the translating thread, during translate only.
   - A stage and a program are the caller's until freed; what program_stage lends is the program's, valid until program_free.
   - No C++ exception leaves an entry. A program that does not translate says so in its facts. Eden's own fatal checks
     (UNREACHABLE, assertions) still end the process, as in the C++ renderer.
   - The library must stay loaded for the process's life once init was called (its threads' pools are freed at their exit).
   - Version 1 translates. Version 2 (7b) says what a pipeline and a draw need of a program: its bindings in binding order
     with their Vulkan types and NVN sources, the push block's fields, each stage's facts, its handle programs, and the C++
     renderer's buffers (contracts) the program depends on, so a caller implements, declines or refuses each,
     and the C++ renderer's per-draw rules for them (eval_handles, uniform_bind_bytes). Its structs are written at the size
     the caller passes (its sizeof): as much as fits, the rest of the caller's zero, so a caller built against another
     version's header reads the fields both know. Version 3: LsrCaps.mesh_num_workgroups (RADV's NumWorkgroups rule, from
     main's #2338) in one of its reserved bytes, which moves the bytes after it: a caller of 1 or 2 is not served.
     Version 4 (7c): LsrCaps.mma, how the device runs a matrix multiply (the path, the software form, the cooperative
     matrices' element orders, the facts they need), at LsrCaps' end: a caller of 3 passes a shorter struct, not served.
     Version 5: the request flags LSR_SLOW_MATRIX and LSR_SLOW_MATRIX_DECIDED, so which programs whose multiplies run
     slowly a caller wants is the caller's (a game's), not the translator's; a caller of 4 sets neither and gets the
     translator's transitional default, as before. (LsrCaps.networks_left_out is named matrix_runs_slowly since: the same
     byte and meaning, a name for what it says rather than for one game's networks.)
     Version 6: the request flag LSR_INLINE_GLOBAL_LOADS names the program whose loads are inlined where the driver needs
     it, and LsrCaps.inline_deku_web_loads, the same byte, is inline_global_loads: whether it does. LSR_SLOW_MATRIX_DECIDED
     is LSR_GAME_DECIDED, the same bit, for both of the game's choices. A caller of 5 that decided gets no inlined loads
     unless it names them.
     Version 7: LsrCaps.table_loads, where global loads find guest memory (lsr_types.h), in the first of its reserved
     bytes: a caller of 4 to 6 has 0 there and gets the search, as before. The C++ renderer's check of the table against
     the search (2) writes into its own miss log, which a caller of this table does not bind: refused.
     Version 8: LsrCaps.nan_guard, the colour NaN guard (lsr_types.h), in the next reserved byte: a caller of 4 to 7 has
     0 there and gets no guard, as before. The C++ renderer has it on (RX_VK_NAN_GUARD=0: off).
   - Not in it yet: the other settings Eden keeps process-wide (mma_layout.h: invariant positions,
     table loops, the mesh fallback's, the fetch and NaN fixes; the C++ renderer decides them on its GPU, a caller of
     this table gets their defaults). The mesh fallback's programs: their buffers' layout is not
     given, refuse them. */
#ifndef LSR_H
#define LSR_H

#include <stddef.h>
#include <stdint.h>

#include "lsr_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LSR_API_VERSION 8u
#define LSR_API_OLDEST 4u   /* (the oldest version lsr_api serves: 3 moved LsrCaps' bytes, 4 grew it) */
/* The format of what version 2 says of a program (the structs below and their meanings, and the C++ renderer's rules they
   are made by: vk_descriptor_facts.h), apart from the table's version: a store of translations keys by it and by the
   translator's stamp */
#define LSR_FACTS_FORMAT 1u

typedef struct LsrStage LsrStage;       /* a stage read and lowered */
typedef struct LsrProgram LsrProgram;   /* a translation's result */

typedef enum LsrOutcome { LSR_TRANSLATED = 0, LSR_LEFT_OUT = 1, LSR_FAILED = 2 } LsrOutcome;

typedef struct LsrStageFacts {
    uint64_t key;         /* its code key (the control section and code hashed, as the C++ renderer keys programs) */
    int32_t nvn_stage;    /* 0 vertex, 1 fragment, 5 compute, 6 task, 7 mesh; -1: not a control section */
    uint8_t ok;           /* it parsed and lowered */
    uint8_t header_only;  /* a graphics header and no code (a mesh program's per-primitive output map) */
    uint8_t reserved[2];
    const char *why;      /* not ok: why (the stage's own text, valid until stage_free) */
} LsrStageFacts;

/* The stages of a request by what they are (null: none): graphics vertex (and fragment); compute; mesh (and task, fragment,
   primitive: the header-only stage) */
typedef struct LsrStages {
    const LsrStage *vertex, *fragment, *compute, *task, *mesh, *primitive;
} LsrStages;

typedef struct LsrProgramFacts {
    uint32_t outcome;            /* LsrOutcome */
    uint32_t stage_count;        /* in descriptor order: vertex, fragment; compute; (task,) mesh, the fallback's vertex, fragment */
    uint32_t workgroup[3];       /* LSR_COMPUTE */
    uint32_t shared_memory;      /* LSR_COMPUTE: bytes */
    uint32_t texture_questions;  /* how many texture questions its stages asked (its variant depends on their answers) */
    uint32_t fallback;           /* the mesh fallback's stages (LSR_MESH_FALLBACK): 1, and then the five below */
    uint32_t fallback_task;      /* a task stage before the mesh stage */
    uint32_t fallback_topology;  /* VkPrimitiveTopology */
    uint32_t fallback_vertices_per_workgroup, fallback_record_words, fallback_payload_words, fallback_task_threads;
    const char *why;             /* not LSR_TRANSLATED: why (the program's own text, valid until program_free) */
} LsrProgramFacts;

typedef struct LsrProgramStage {
    uint32_t vk_stage;        /* VkShaderStageFlagBits */
    int32_t nvn_stage;        /* whose banks it reads */
    const uint32_t *spirv;    /* its SPIR-V */
    size_t spirv_words;
    const uint8_t *c1;        /* the constants it reads as bank 1 */
    size_t c1_size;
} LsrProgramStage;

/* ---- version 2: what a pipeline and a draw need ---- */

/* A storage buffer's role. NVN_SLOT: one of the game's buffers, its address in the bank. GLOBAL_TABLE: a table of count
   entries the translation found (Info::global_tables), each 16 bytes in the bank (address, size); entries past the game's
   table hold whatever the bank has. POINTER_TABLE: the C++ renderer's own table at c0+0x880 (count 3, vk_bank.cpp), GPU
   only. MISS_LOG: the C++ renderer's diagnostic buffer at c0+0xff0 (only under RX_VK_MISS_LOG*, RX_VK_GP_TABLE=2).
   SIM_TURF: simulated turf's private list (role_bits: pool, creator); optional: binding the game's buffer at the address
   word declines it, as the C++ renderer does when its monitor is not ready */
typedef enum LsrStorageRole {
    LSR_STORAGE_NVN_SLOT = 0, LSR_STORAGE_GLOBAL_TABLE = 1, LSR_STORAGE_POINTER_TABLE = 2, LSR_STORAGE_MISS_LOG = 3,
    LSR_STORAGE_SIM_TURF = 4
} LsrStorageRole;
enum { LSR_SIM_TURF_POOL = 1, LSR_SIM_TURF_CREATOR = 2 };
/* Where a texel buffer's, texture's or image's handle comes from. WORD: the word at bank+offset (element k at +k*step).
   PAIR: (word at bank+offset << shift) | (word at bank2+offset2 << shift2), each element at +k*step. PROGRAM: handle
   program handle_program of the stage (program_handle_code, eval_handles) */
typedef enum LsrHandleKind { LSR_HANDLE_NONE = 0, LSR_HANDLE_WORD = 1, LSR_HANDLE_PAIR = 2, LSR_HANDLE_PROGRAM = 3 } LsrHandleKind;
enum {
    LSR_BINDING_WRITTEN = 1, LSR_BINDING_READ = 2, LSR_BINDING_INTEGER = 4, LSR_BINDING_DEPTH = 8, LSR_BINDING_MULTISAMPLE = 16,
    LSR_BINDING_TYPE_FIXED = 32,   /* the texture type is the instruction's own (no answer about the bound texture set it) */
};

/* One binding of the program's descriptor set 0, in binding order. A storage buffer's address is the 8 bytes at
   bank+offset+16*k (the size at +8); the shader counts its offsets from the address rounded down to LsrCaps.storage_align,
   and the range is at least 16 bytes. A uniform buffer is bank `bank` (1: the stage's own c1, program_stage's c1;
   0 and 2: the driver's banks; 3..18: the game's buffers 0..15), of which the stage reads bytes_read bytes; element k of
   an array is bank bank+k, and bytes_read the most of any element's. What to bind of it: uniform_bind_bytes. The
   pointers are lent until program_free */
typedef struct LsrBinding {
    uint32_t binding;           /* its number in set 0 */
    uint32_t descriptor_type;   /* VkDescriptorType */
    uint32_t count;             /* array elements */
    uint32_t vk_stage;          /* VkShaderStageFlagBits */
    uint32_t stage_index;       /* the program stage it belongs to */
    int32_t nvn_stage;          /* whose banks it reads */
    uint32_t flags;             /* LSR_BINDING_* */
    uint32_t view_type;         /* VkImageViewType of a texture or an image */
    uint32_t format;            /* VkFormat of an image (VK_FORMAT_UNDEFINED: formatless) */
    uint32_t texture_type;      /* LsrTextureType of a texture or an image */
    uint32_t bytes_read;        /* a uniform buffer: the bytes of the bank the stage reads */
    uint32_t role, role_bits;   /* a storage buffer: LsrStorageRole and its bits */
    uint32_t handle_kind;       /* LsrHandleKind of a texel buffer, texture or image */
    uint32_t bank, offset, step, shift;    /* the source word (a uniform buffer: bank alone) */
    uint32_t bank2, offset2, shift2;       /* LSR_HANDLE_PAIR's second word */
    uint32_t handle_program;    /* LSR_HANDLE_PROGRAM's index into the stage's handle programs */
    const uint8_t *binds_nothing;   /* a texture: count bytes, 1 where the element binds nothing; else null */
} LsrBinding;

/* The push block every stage of the program shares (Eden's layout, backend/spirv/emit_spirv.h): the fields' byte offsets.
   used: any stage reads it (push nothing otherwise). Push `size` bytes; a field the draw has no value for takes its
   default: the down factor (a float) 1.0f, every other word 0. The render area (4 floats: width, height, 0, 0) and the
   rescaling words are two layouts of the same bytes, both from the block's start: a stage reads one or the other
   (LSR_STAGE_RENDER_AREA, LSR_STAGE_RESCALING). contracts: LSR_PUSH_GUEST_PAGES (the u64 address of the guest page table at guest_pages, which the C++
   renderer builds; set where any stage uses global memory, a superset of the stages that load it), LSR_PUSH_TASK_FIRST
   (a native task stage: the u64 address of the draw's first workgroup word at task_first, 16 bytes a draw; set for every
   native task stage, a superset of those that read it, under RX_VK_MESH_FIRST=1),
   LSR_PUSH_FALLBACK (the mesh fallback's buffers, refused in version 2) */
enum { LSR_PUSH_GUEST_PAGES = 1, LSR_PUSH_TASK_FIRST = 2, LSR_PUSH_FALLBACK = 4 };
typedef struct LsrPush {
    uint32_t size, stages, used, contracts;
    uint32_t render_area, rescaling_textures, rescaling_images, down_factor;
    uint32_t guest_pages, task_first, fallback_payload, fallback_records, fallback_indirect;
    uint32_t reserved;
} LsrPush;

/* What a stage reads, writes and observes */
enum {
    LSR_STAGE_GLOBAL_MEMORY = 1, LSR_STAGE_RENDER_AREA = 2, LSR_STAGE_RESCALING = 4, LSR_STAGE_STORAGE_WRITTEN = 8,
    LSR_STAGE_BARE_BOUNDS = 16,   /* Info::native_global_bounds: its storage buffers' lengths bound candidate pointers */
};
enum {   /* lanes: what can tell the subgroup it runs in (a compute stage's pin to 32 lanes) */
    LSR_LANES_VOTE = 1, LSR_LANES_MASK = 2, LSR_LANES_INVOCATION_ID = 4, LSR_LANES_SHUFFLES = 8, LSR_LANES_QUAD_SHUFFLES = 16,
    LSR_LANES_MATRIX = 32, LSR_LANES_FSWZADD = 64,
};
typedef struct LsrStageInfo {
    uint32_t inputs_read;        /* generic inputs read, a bit each */
    uint32_t outputs_stored;     /* generic outputs stored, a bit each */
    uint8_t color_components[8]; /* a fragment stage: the components of each target it writes (0: none) */
    uint32_t flags;              /* LSR_STAGE_* */
    uint32_t lanes;              /* LSR_LANES_* */
    uint32_t handle_programs;    /* how many (program_handle_code) */
    uint32_t reserved;
} LsrStageInfo;

/* eval_handles' questions about the draw, of the stage the handle program belongs to. A storage binding is counted among
   the stage's storage buffers, in binding order; its base is its 8-byte address word as the bank has it (at
   LsrBinding's bank+offset, not rounded down: a base not 16-byte aligned is no table whose count is read). read_cbuf: a constant-bank word. read_storage: the word at base+offset (0 for a binding the stage has
   not). storage_base: the base (0: none, or a binding the stage has not). storage_header: the buffer's size word and its
   first three words read at once; 0 when they cannot be read. The answers must not depend on how often they are asked.
   Called during the call, on its thread */
typedef struct LsrHandleEnv {
    void *ctx;
    uint32_t (*read_cbuf)(void *ctx, uint32_t bank, uint32_t offset);
    uint32_t (*read_storage)(void *ctx, uint32_t storage_binding, uint32_t offset);
    uint64_t (*storage_base)(void *ctx, uint32_t storage_binding);
    int (*storage_header)(void *ctx, uint32_t storage_binding, uint64_t *size, uint32_t words[3]);
} LsrHandleEnv;

typedef struct LsrApi {
    uint32_t version;   /* LSR_API_VERSION */
    uint32_t size;      /* sizeof(LsrApi) */
    /* The GPU every later translation is made for, and where log lines go while no renderer of this library runs (log may be
       null: dropped; called from any translating thread; the first init's stays). 1: taken (or the same caps again); 0:
       refused, the translator was told other caps before (it keeps them); -1: caps no device has (caps_fault names why:
       taken nothing) or memory ran out (caps_fault null: the caps are then taken all the same, the same caps again answer
       1, and translations may fail for memory) */
    int (*init)(const LsrCaps *caps, void (*log)(void *ctx, const char *line), void *log_ctx);
    /* What translated programs are good for: the translator's source stamp and what it was told (0 before init). A store of
       translations keys by this, LSR_API_VERSION and its own request's inputs */
    uint64_t (*stamp)(void);
    /* A stage read and lowered from its control section (0xd8 bytes) and its code area. Null only when memory ran out; a
       stage that is no NVN2 one or does not lower says so in its facts */
    LsrStage *(*parse)(const uint8_t *control, size_t control_size, const uint8_t *area, size_t area_size);
    void (*stage_facts)(const LsrStage *stage, LsrStageFacts *out);
    void (*stage_free)(LsrStage *stage);
    /* A program translated, asking env its questions. Null only when memory ran out */
    LsrProgram *(*translate)(const LsrRequest *request, const LsrStages *stages, const LsrEnv *env);
    void (*program_facts)(const LsrProgram *program, LsrProgramFacts *out);
    /* Stage i of a translated program; 0 when i is not one */
    int (*program_stage)(const LsrProgram *program, uint32_t i, LsrProgramStage *out);
    void (*program_free)(LsrProgram *program);
    /* ---- version 2 ---- */
    /* The program's bindings, written into out (each `stride` bytes, the caller's sizeof) up to capacity; answers how many
       there are (ask again with room when more) */
    uint32_t (*program_bindings)(const LsrProgram *program, size_t stride, LsrBinding *out, uint32_t capacity);
    void (*program_push)(const LsrProgram *program, size_t size, LsrPush *out);
    /* Stage i's facts; 0 when i is not one */
    int (*program_stage_info)(const LsrProgram *program, uint32_t i, size_t size, LsrStageInfo *out);
    /* Handle program `index` of stage i: its words, lent until program_free; 0 when there is none */
    int (*program_handle_code)(const LsrProgram *program, uint32_t i, uint32_t index, const uint32_t **words, size_t *count);
    /* A handle program's table of `count` elements (its binding's count) into out, as the C++ renderer binds it per draw
       (stage_handles, vk_handle_table.h): each element's handle by Eden's evaluator (0, no handle, where it cannot be
       evaluated), and 0 for the elements at and behind the game's own count of its table, which name released slots. The
       first 16 constant-bank words it reads are asked once for all the elements. 0: a null argument, nothing written */
    int (*eval_handles)(const uint32_t *code, size_t words, uint32_t count, const LsrHandleEnv *env, uint32_t *out);
    /* The bytes to bind of a uniform binding's bank (uniform_range's rule): of the driver's banks (0, 2) bytes_read rounded
       up to 16, from 16 to 0xA00; of c1 its c1_size bytes rounded up to 16, at least 16; of a game buffer (3..18) bytes_read,
       or all of it where the stage's usage is not known (bytes_read 0), within its bound_size where that is known (not 0), at least 16, at most
       max_range (the device's maxUniformBufferRange); 0 for another bank */
    uint64_t (*uniform_bind_bytes)(uint32_t bank, uint32_t bytes_read, uint64_t c1_size, uint64_t bound_size, uint64_t max_range);
    /* ---- version 4 ---- */
    /* Why init would refuse caps as no device's (an alignment under 16, a boolean not 0 or 1, reserved bytes not 0, a matrix
       multiply combination that does not hold together: lsr_types.h LsrMma; from version 7, table_loads other than 0 or
       1), as text of the library's own, valid while it is loaded; null when it takes them. The caps' consistency only: whether the device has turned on what they say (the
       cooperative matrix feature, quad operations, Dot2's extension) is the caller's, and its pipelines fail otherwise */
    const char *(*caps_fault)(const LsrCaps *caps);
} LsrApi;

/* The table for this version, or null when the library does not serve it */
typedef const LsrApi *(*lsr_api_fn)(uint32_t version);
#ifdef _WIN32
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const LsrApi *lsr_api(uint32_t version);

#ifdef __cplusplus
}
#endif

#endif
