/* The engine API: the renderer's generic Vulkan entries that the game's ported graphics code calls (game-gfx, through
   host/game_host.h's hos_gfx_engine), as MkwVkRenderer.engine (vk_api.h). C, and generic: no name of the console's
   graphics API, nothing of the game's. The table is null unless the renderer runs with RX_VK_ENGINE.

   The Rust mirror is game/crates/host-sys/src/gfx_engine.rs: its constants are this header's layout as
   tests/engine_abi_test.c prints it, and tests/test_engine_abi.py holds the two together. Each step of the port appends
   its entries at the end and bumps MKWVK_ENGINE_VERSION; a caller reads `size` to know which entries a table has. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MKWVK_ENGINE_VERSION 2
#define MKWVK_ENG_STAGES 8   /* vertex 0, fragment 1, geometry 2, tess control 3, tess eval 4, compute 5, task 6, mesh 7 */
enum { MKWVK_ENG_UNIFORM = 0, MKWVK_ENG_STORAGE = 1 };                        /* bind_buffers kinds */
enum { MKWVK_ENG_TEXTURE = 0, MKWVK_ENG_IMAGE = 1, MKWVK_ENG_SAMPLER = 2 };   /* bind_handles kinds */

typedef struct MkwVkEngList MkwVkEngList;                                     /* opaque: a command list */
typedef struct MkwVkEngRange { uint64_t address, size; } MkwVkEngRange;       /* a buffer range: GPU address, bytes */
/* what a list is begun with. census_site: the original recording's BeginRecording return address, the draw-tuple
   census's key while the port migrates (removed with the census). secondary: 1, recorded as a Vulkan secondary command
   buffer, run inside its caller's rendering; 0, a primary. reserved: 0 */
typedef struct MkwVkEngListDesc { uint64_t census_site; uint32_t secondary, reserved; } MkwVkEngListDesc;
typedef struct MkwVkEngEvent { uint64_t address; uint32_t value, mode; } MkwVkEngEvent;   /* the event object's address; mode as the game passes it */

typedef struct MkwVkEngine {
    uint32_t version, size;   /* MKWVK_ENGINE_VERSION the renderer was built with; the table's size in bytes */
    /* a list begun (null: none can be had), ended (then submitted or called), or dropped unended (nothing of it runs) */
    MkwVkEngList *(*list_begin)(const MkwVkEngListDesc *d);
    void (*list_end)(MkwVkEngList *l);
    void (*list_discard)(MkwVkEngList *l);
    /* n buffer ranges (kind MKWVK_ENG_UNIFORM / _STORAGE) or handles (MKWVK_ENG_TEXTURE / _IMAGE / _SAMPLER) bound to a
       stage's slots from first */
    void (*bind_buffers)(MkwVkEngList *l, uint32_t kind, uint32_t stage, uint32_t first, uint32_t n, const MkwVkEngRange *r);
    void (*bind_handles)(MkwVkEngList *l, uint32_t kind, uint32_t stage, uint32_t first, uint32_t n, const uint64_t *h);
    /* version 2: compute recording and queue-order submit */
    void     (*bind_program)(MkwVkEngList *l, uint64_t program_object, uint32_t stages);
    void     (*dispatch)(MkwVkEngList *l, uint32_t x, uint32_t y, uint32_t z);
    void     (*dispatch_indirect)(MkwVkEngList *l, uint64_t address);
    void     (*barrier)(MkwVkEngList *l, uint32_t flags);            /* the game's barrier bits, mapped by the backend */
    void     (*event_signal)(MkwVkEngList *l, const MkwVkEngEvent *e);
    void     (*event_wait)(MkwVkEngList *l, const MkwVkEngEvent *e);
    void     (*report_counter)(MkwVkEngList *l, uint32_t type, uint64_t address);
    void     (*copy_texture)(MkwVkEngList *l, uint64_t src_object, uint64_t dst_object, const void *regions, uint32_t region_bytes);
    uint64_t (*list_submit)(MkwVkEngList *l, uint64_t queue_object);  /* ends ownership; returns the value a wait waits for */
    int      (*wait)(uint64_t value, uint64_t timeout_ns);            /* 1 reached, 0 timeout */
} MkwVkEngine;

/* the layout the Rust mirror holds too (game/crates/host-sys/src/gfx_engine.rs; tests/test_engine_abi.py): 64-bit */
#ifdef __cplusplus
#define MKWVK_ENG_LAYOUT(c) static_assert(c, "engine_api.h's layout (gfx_engine.rs mirrors it)")
#else
#define MKWVK_ENG_LAYOUT(c) _Static_assert(c, "engine_api.h's layout (gfx_engine.rs mirrors it)")
#endif
MKWVK_ENG_LAYOUT(sizeof(MkwVkEngRange) == 16 && offsetof(MkwVkEngRange, size) == 8);
MKWVK_ENG_LAYOUT(sizeof(MkwVkEngListDesc) == 16 && offsetof(MkwVkEngListDesc, secondary) == 8 &&
                 offsetof(MkwVkEngListDesc, reserved) == 12);
MKWVK_ENG_LAYOUT(sizeof(MkwVkEngEvent) == 16 && offsetof(MkwVkEngEvent, value) == 8 &&
                 offsetof(MkwVkEngEvent, mode) == 12);
MKWVK_ENG_LAYOUT(sizeof(MkwVkEngine) == 128 && offsetof(MkwVkEngine, list_begin) == 8 &&
                 offsetof(MkwVkEngine, bind_buffers) == 32 && offsetof(MkwVkEngine, bind_handles) == 40 &&
                 offsetof(MkwVkEngine, bind_program) == 48 && offsetof(MkwVkEngine, dispatch) == 56 &&
                 offsetof(MkwVkEngine, dispatch_indirect) == 64 && offsetof(MkwVkEngine, barrier) == 72 &&
                 offsetof(MkwVkEngine, event_signal) == 80 && offsetof(MkwVkEngine, event_wait) == 88 &&
                 offsetof(MkwVkEngine, report_counter) == 96 && offsetof(MkwVkEngine, copy_texture) == 104 &&
                 offsetof(MkwVkEngine, list_submit) == 112 && offsetof(MkwVkEngine, wait) == 120);
#undef MKWVK_ENG_LAYOUT

#ifdef __cplusplus
}
#endif
