/* (longshot) The trace file of HOS_RX_TRACE: one frame of the calls the host makes to the renderer (gpu/vk/vk_api.h
   MkwVkRenderer), with the guest memory the renderer reads, written by host/rx_trace.c and played with no game by
   host/rx_trace_play.c (longshot --play-trace). Both read and write it through the functions below, and so does
   tests/test_rx_trace_format.py, which needs neither the game nor Vulkan.

   A trace is made from the game (its textures, geometry and shader code are in it): it never leaves the PC.

   Layout, little-endian, nothing compressed:

     RxTraceHeader                 what the player checks before it touches anything else (rx_trace_refusal)
     the state at the snapshot     as it is when the present HOS_RX_TRACE_AT named has been made; records, in this order:
       IMAGE ...                     every image whose content the GPU wrote (a render target, a shadow map, a table a
                                     dispatch filled, a texture the game drew once): read back from the renderer, which
                                     alone has them. The player hands them back before a round
       POOLS, VMAPS                  the memory pools and the virtual pools' page tables (what gpu_pools, gpu_guest and
                                     gpu_ptr answer from)
       MEM ...                       every page of the pools that is not all zero, in runs of pages
       MEM ...                       the control sections of the programs alive (outside the pools)
       POOL_CREATED ...              one per pool
       REG_SAMPLER ..., TEX_CREATED ..., REG_TEXTURE ..., EVENT_SIGNAL ..., PROG_CREATED ...
                                     the samplers and textures registered, the textures alive, the value of each event
                                     the game signalled and the programs alive, as calls for the player to make
     FRAME_BEGIN
     the frame                     every call between the present HOS_RX_TRACE_AT named and the next one, that one
                                   included, in the order they were made. Before a call come the MEM records of the guest
                                   pages written since the call before (whole pages, in runs) and of the objects outside
                                   the pools that the call's recordings point to, and POOLS or VMAPS when they changed.
     FRAME_END                     a file without it was cut short: the player refuses it

   A record is an RxTraceRecord, its payload (the struct named beside its kind below, then what the comment there says
   follows it) and zeros up to the next multiple of 8 bytes, so a payload read into memory at a multiple of 8 is
   aligned for its struct.

   The payloads hold the host's own structs (nvn_tex, nvn_prog, the command records of gpu/render/rx_nvn.h) as they
   are in memory, and the command records hold host pointers into the guest window (programs). So a trace plays only
   in the build that recorded it, with the guest window at the same address: the header carries the build's version, a
   check of the structs' sizes and the window's address, and rx_trace_refusal says which of them differs.

   The textures a command record names are not in the guest window: host/nvn_native.c gives a recording a copy of its
   own of each texture object (tex_copy), in the recording process's heap, an address that means nothing in another
   process. So a SUBMIT record carries those copies after its recordings, and each pointer to one is written as
   RX_TRACE_TEX_TAG | its place among them; the player puts the address of the record's copy there before it hands
   the recording over (rx_trace_walk finds the pointers for both).

   Not in a trace: the renderer's own images that no texture of the game names (a temporal upscaler's history, frame
   generation's); multisampled and sparse images (IMAGE records without texels); fence waits (nvn_wait: fence values count a run's submits); resize and
   set_texture_pool_size; what the renderer itself asks the host while it runs. */
#ifndef RX_TRACE_FORMAT_H
#define RX_TRACE_FORMAT_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../gpu/render/rx_nvn.h"
#include "../gpu/vk/vk_api.h"   /* (MkwVkTraceImage: an IMAGE record is the renderer's own description of an image) */

#define RX_TRACE_MAGIC "LSRXTRC1"
/* (2: a submit carries the textures its recordings name; 3: the state has the programs; 4: and the images the GPU wrote,
   taken once the snapshot's present is made) */
#define RX_TRACE_VERSION 4
/* a texture pointer of a recording in the file: the tag (no address a process can have) and the texture's place in its
   SUBMIT record's list */
#define RX_TRACE_TEX_TAG 0xFFFF000000000000ull
#define RX_TRACE_TEX_MASK 0xFFFFFFFF00000000ull

typedef struct RxTraceHeader {
    char magic[8];             /* RX_TRACE_MAGIC, no terminator */
    uint32_t format;           /* RX_TRACE_VERSION */
    uint32_t api;              /* MKWVK_API_VERSION of the build that recorded */
    uint64_t structs;          /* rx_trace_struct_check() there */
    uint64_t guest_base;       /* the guest window's host address and size: the command records' pointers lie in it */
    uint64_t guest_size;
    uint64_t vbase, vpage;     /* the virtual pools' first GPU address and their page size (host/nvn_native.c) */
    uint64_t present;          /* HOS_RX_TRACE_AT: the frame recorded is the one after this present */
    float aspect_ratio;        /* MkwVkHost.aspect_ratio and wide_menus as the recording run answered them */
    float wide_margin;
    uint32_t depth_minus_w;    /* MkwVkHost.depth_minus_w */
    uint32_t pad;
    char build[128];           /* LONGSHOT_VERSION, terminated (cut to fit) */
} RxTraceHeader;
_Static_assert(sizeof(RxTraceHeader) == 208, "the trace header's layout is the file's");

typedef struct RxTraceRecord {
    uint32_t kind;             /* RX_TRACE_* */
    uint32_t thread;           /* the thread that made the call (for reading a trace: the player uses one thread) */
    uint64_t size;             /* the payload's bytes, before the zeros that fill it up to a multiple of 8 */
    uint64_t seq;              /* 1, 2, 3...: the order the records were made in */
    uint64_t tick;             /* the guest tick at the call (hos_ticks): what MkwVkHost.ticks answers while it plays */
} RxTraceRecord;
_Static_assert(sizeof(RxTraceRecord) == 32, "the trace record's layout is the file's");

enum {
    RX_TRACE_POOLS = 1,        /* RxTracePools, then n {guest address, size} pairs of 64-bit words */
    RX_TRACE_VMAPS,            /* RxTraceVmaps, then for each of the n virtual pools, as 64-bit words: its GPU address,
                                  its size, and the guest address of each of its size / vpage pages (0: not mapped) */
    RX_TRACE_MEM,              /* RxTraceMem, then the bytes of guest memory from that address on */
    RX_TRACE_ZERO,             /* RxTraceSpan {lo, hi}: guest memory the game freed, zero from here on */
    RX_TRACE_FRAME_BEGIN,      /* nothing: the state is whole, the frame's records follow */
    RX_TRACE_FRAME_END,        /* nothing: the frame is whole */
    /* the calls, each the MkwVkRenderer entry of its name */
    RX_TRACE_SUBMIT,           /* RxTraceSubmit, then n 64-bit sizes, then the n recordings (NOP_BEGIN to NOP_END), then
                                  the n_tex textures (nvn_tex) their tagged pointers name */
    RX_TRACE_PRESENT,          /* RxTracePresent */
    RX_TRACE_EVENT_SIGNAL,     /* RxTraceEvent */
    RX_TRACE_REG_TEXTURE,      /* RxTraceRegTexture */
    RX_TRACE_REG_SAMPLER,      /* RxTraceRegSampler */
    RX_TRACE_TEX_CREATED,      /* nvn_tex */
    RX_TRACE_TEX_RELEASED,     /* nvn_tex */
    RX_TRACE_PROG_CREATED,     /* nvn_prog */
    RX_TRACE_PROG_RELEASED,    /* nvn_prog */
    RX_TRACE_POOL_CREATED,     /* RxTraceSpan {GPU address, size} */
    RX_TRACE_VMAP_CHANGING,    /* RxTraceSpan {GPU address, size} */
    RX_TRACE_INVALIDATE,       /* RxTraceSpan {GPU address, size} */
    RX_TRACE_FINISH,           /* nothing */
    RX_TRACE_WRITE_TEXELS,     /* RxTraceTexels, then the bytes texels the call was given */
    RX_TRACE_READ_TEXELS,      /* RxTraceTexels: guest is where the texels go (0: not guest memory, the call is left out) */
    /* state again (after the calls: a kind's number stays what it was) */
    RX_TRACE_IMAGE,            /* MkwVkTraceImage (gpu/vk/vk_api.h), then its bytes texels in the order it says there; none
                                  for an image the renderer could not read back (MKWVK_TRACE_IMAGE_NOT_READ) */
    RX_TRACE_KINDS_
};

typedef struct { uint32_t generation, n; } RxTracePools;   /* generation: MkwVkHost.maps_generation */
typedef struct { uint32_t generation, n; } RxTraceVmaps;   /* generation: MkwVkHost.vmap_generation */
typedef struct { uint64_t guest; } RxTraceMem;
typedef struct { uint64_t a, b; } RxTraceSpan;
/* with_queue 0: nvn_submit, 1: nvn_submit_q. placed: 0 in the file; the player sets it in its copy of the record once
   the tagged pointers are addresses, so a frame played again is not walked again */
typedef struct { uint64_t queue; uint32_t n, with_queue, n_tex, placed; } RxTraceSubmit;
typedef struct { uint32_t has_tex, has_crop; int32_t crop[4]; nvn_tex tex; } RxTracePresent;
typedef struct { uint64_t gpu; uint32_t value, pad; } RxTraceEvent;
typedef struct { int32_t slot; uint32_t has_view; nvn_view view; nvn_tex tex; } RxTraceRegTexture;
typedef struct { int32_t slot; uint32_t pad; nvn_samp_par par; } RxTraceRegSampler;
typedef struct {
    nvn_tex tex;
    uint32_t level, layer0;
    NVNcopyRegion r;
    uint64_t row, img;         /* the row and image pitches */
    uint64_t guest, bytes;
} RxTraceTexels;

/* A number that changes when a struct the trace holds changes its size or one of the fields below moves. It does not
   see a field that keeps its place and changes its meaning: that is a new RX_TRACE_VERSION or MKWVK_API_VERSION. */
static inline uint64_t rx_trace_struct_check(void) {
    const uint64_t v[] = {
        NOP_COUNT_, sizeof(nvn_op_hdr), sizeof(nvn_tex), sizeof(nvn_view), sizeof(nvn_samp_par), sizeof(nvn_prog),
        sizeof(nvn_texdesc), sizeof(nvn_texlayout), sizeof(NVNcopyRegion), sizeof(NVNbufferRange),
        offsetof(nvn_tex, d), offsetof(nvn_tex, L), offsetof(nvn_tex, gpu), offsetof(nvn_tex, serial),
        offsetof(nvn_prog, sd), offsetof(nvn_prog, serial),
        sizeof(nvn_p_set_rt), sizeof(nvn_p_clear_color), sizeof(nvn_p_clear_ds), sizeof(nvn_p_viewports),
        sizeof(nvn_p_scissor), sizeof(nvn_p_flag), sizeof(nvn_p_render_cond), sizeof(nvn_p_depth_range),
        sizeof(nvn_p_bind_program), sizeof(nvn_p_bind_state), sizeof(nvn_p_bind_vattr), sizeof(nvn_p_bind_vstream),
        sizeof(nvn_p_bind_vbuf), sizeof(nvn_p_bind_buf), sizeof(nvn_p_bind_handles), sizeof(nvn_p_bind_bufs),
        sizeof(nvn_p_stencil), sizeof(nvn_p_poly_offset), sizeof(nvn_p_draw), sizeof(nvn_p_draw_idx),
        sizeof(nvn_p_dispatch), sizeof(nvn_p_set_pool), sizeof(nvn_p_copy_bt), sizeof(nvn_p_copy_tt),
        sizeof(nvn_p_clear_tex), sizeof(nvn_p_copy_stride), sizeof(nvn_p_blend_color), sizeof(nvn_p_signal),
        sizeof(nvn_p_wait_event), sizeof(nvn_p_counter), sizeof(nvn_p_copy_bb), sizeof(nvn_p_update_ub),
        sizeof(nvn_p_push_const), sizeof(nvn_p_clear_buf), sizeof(nvn_p_restart), sizeof(nvn_p_draw_indirect),
        sizeof(nvn_p_dispatch_indirect), sizeof(nvn_p_draw_mesh),
        sizeof(RxTraceRecord), sizeof(RxTracePools), sizeof(RxTraceVmaps), sizeof(RxTraceMem), sizeof(RxTraceSpan),
        sizeof(RxTraceSubmit), sizeof(RxTracePresent), sizeof(RxTraceEvent), sizeof(RxTraceRegTexture),
        sizeof(RxTraceRegSampler), sizeof(RxTraceTexels), sizeof(MkwVkTraceImage), offsetof(MkwVkTraceImage, bytes),
        RX_TRACE_KINDS_,
    };
    uint64_t h = 0xcbf29ce484222325ull;   /* (FNV-1a over the words' bytes) */
    for (size_t i = 0; i < sizeof v; i++) h = (h ^ ((const uint8_t *)v)[i]) * 0x100000001b3ull;
    return h;
}

/* Why this build cannot play a trace with that header, as the end of "the trace ...": NULL when it can, else buf with what
   differs (both values). What has to match is what the trace stores and the renderer reads: the format, the renderer's
   interface version, the layout digest (rx_trace_struct_check: the structs and op encodings in the file) and the guest
   window. NOT the build: a trace recorded by one build plays on another with the same layouts, which is how a change to
   the renderer is judged (the header's build string says who recorded it, for the log only). api, structs and the guest
   window are the playing build's. */
static inline const char *rx_trace_refusal(const RxTraceHeader *h, uint32_t api, uint64_t structs, uint64_t guest_base,
                                           uint64_t guest_size, char *buf, size_t n) {
    if (memcmp(h->magic, RX_TRACE_MAGIC, sizeof h->magic)) return "is not a Longshot trace (HOS_RX_TRACE writes them)";
    if (h->format != RX_TRACE_VERSION) {
        snprintf(buf, n, "is in trace format %u; this build reads format %u", h->format, (unsigned)RX_TRACE_VERSION);
        return buf;
    }
    if (h->api != api) {
        snprintf(buf, n, "was recorded with renderer interface version %u; this build has %u (record it again with this build)",
                 h->api, api);
        return buf;
    }
    if (h->structs != structs) {
        snprintf(buf, n, "was recorded with other layouts of the structs and op records it stores (digest %016llx; this build %016llx): "
                 "record it again with this build", (unsigned long long)h->structs, (unsigned long long)structs);
        return buf;
    }
    if (h->guest_base != guest_base || h->guest_size != guest_size) {
        snprintf(buf, n, "was recorded with the guest window at %#llx (%#llx bytes); this run has it at %#llx (%#llx bytes)",
                 (unsigned long long)h->guest_base, (unsigned long long)h->guest_size, (unsigned long long)guest_base,
                 (unsigned long long)guest_size);
        return buf;
    }
    return NULL;
}

static inline uint64_t rx_trace_padded(uint64_t n) { return (n + 7) & ~7ull; }

/* The pointers a recording holds that the renderer follows (gpu/vk/vk_replay.cpp replay): the textures of NOP_SET_RT,
   the copies and NOP_CLEAR_TEX, and NOP_BIND_PROGRAM's program. fn is given where each one is in the recording (8
   bytes, read and written with memcpy) and whether it is a program's; it returns 0 to stop the walk. Returns the
   recording's bytes, NOP_BEGIN to NOP_END with its header, or 0 when it is no recording, does not end within cap bytes
   (cap 0: as long as it is), or fn stopped it. fn NULL: only measured. */
typedef int (*rx_trace_pointer_fn)(void *ctx, uint8_t *field, int is_program);
static inline uint64_t rx_trace_walk(uint8_t *start, uint64_t cap, rx_trace_pointer_fn fn, void *ctx) {
    uint8_t *p = start;
    for (;;) {
        nvn_op_hdr h;
        const uint64_t at = (uint64_t)(p - start);
        if (cap && (at > cap || cap - at < 8)) return 0;
        memcpy(&h, p, sizeof h);
        if (h.size < 8 || (h.size & 7) || h.op >= NOP_COUNT_ || (cap && h.size > cap - at)) return 0;
        uint8_t *a = p + 8;
        const size_t avail = h.size - 8;
        int ok = 1;
        if (fn) switch (h.op) {
        case NOP_SET_RT:
            if (avail >= sizeof(nvn_p_set_rt)) {
                int32_t n;
                memcpy(&n, a + offsetof(nvn_p_set_rt, n), sizeof n);
                for (int32_t i = 0; i < n && i < 8 && ok; i++)
                    ok = fn(ctx, a + offsetof(nvn_p_set_rt, color) + (size_t)i * sizeof(const nvn_tex *), 0);
                if (ok) ok = fn(ctx, a + offsetof(nvn_p_set_rt, depth), 0);
            }
            break;
        case NOP_BIND_PROGRAM:
            if (avail >= sizeof(nvn_p_bind_program)) ok = fn(ctx, a + offsetof(nvn_p_bind_program, prog), 1);
            break;
        case NOP_COPY_B2T: case NOP_COPY_T2B:
            if (avail >= sizeof(nvn_p_copy_bt)) ok = fn(ctx, a + offsetof(nvn_p_copy_bt, tex), 0);
            break;
        case NOP_COPY_T2T:
            if (avail >= sizeof(nvn_p_copy_tt))
                ok = fn(ctx, a + offsetof(nvn_p_copy_tt, src), 0) && fn(ctx, a + offsetof(nvn_p_copy_tt, dst), 0);
            break;
        case NOP_CLEAR_TEX:
            if (avail >= sizeof(nvn_p_clear_tex)) ok = fn(ctx, a + offsetof(nvn_p_clear_tex, tex), 0);
            break;
        default: break;
        }
        if (!ok) return 0;
        p += h.size;
        if (h.op == NOP_END) return (uint64_t)(p - start);
    }
}

/* ---- the writer: 1 when all of it was written ---- */
static inline int rx_trace_write_header(FILE *f, const RxTraceHeader *h) { return fwrite(h, sizeof *h, 1, f) == 1; }
/* a record whose payload is head (a struct above, or nothing) and then data (what follows it, or nothing) */
static inline int rx_trace_write(FILE *f, uint32_t kind, uint32_t thread, uint64_t seq, uint64_t tick, const void *head,
                                 size_t nhead, const void *data, size_t ndata) {
    static const uint8_t zeros[8];
    RxTraceRecord r;
    r.kind = kind, r.thread = thread, r.size = (uint64_t)nhead + ndata, r.seq = seq, r.tick = tick;
    const size_t fill = (size_t)(rx_trace_padded(r.size) - r.size);
    return fwrite(&r, sizeof r, 1, f) == 1 && (!nhead || fwrite(head, nhead, 1, f) == 1) &&
           (!ndata || fwrite(data, ndata, 1, f) == 1) && (!fill || fwrite(zeros, fill, 1, f) == 1);
}

/* ---- the reader ---- */
static inline int rx_trace_read_header(FILE *f, RxTraceHeader *h) { return fread(h, sizeof *h, 1, f) == 1; }
/* the next record's head: 1 read, 0 the file ends here, -1 it is cut short or is no record */
static inline int rx_trace_read(FILE *f, RxTraceRecord *r) {
    const size_t n = fread(r, 1, sizeof *r, f);
    if (!n) return 0;
    return n == sizeof *r && r->kind >= 1 && r->kind < RX_TRACE_KINDS_ ? 1 : -1;
}
/* n bytes of the payload of the record just read (in parts, in order, n in all at most its size) */
static inline int rx_trace_read_bytes(FILE *f, void *dst, uint64_t n) { return !n || fread(dst, (size_t)n, 1, f) == 1; }
/* past the zeros after the payload, once all of it was read */
static inline int rx_trace_read_fill(FILE *f, const RxTraceRecord *r) {
    uint8_t zeros[8];
    return rx_trace_read_bytes(f, zeros, rx_trace_padded(r->size) - r->size);
}
/* the same over records held in memory (buf at a multiple of 8, len bytes): the record at *at and where its payload is,
   *at moved past it. 1, 0 at the end, -1 when what is there is cut short or is no record */
static inline int rx_trace_next(const uint8_t *buf, uint64_t len, uint64_t *at, RxTraceRecord *r, const uint8_t **payload) {
    if (*at == len) return 0;
    if (len - *at < sizeof *r) return -1;
    memcpy(r, buf + *at, sizeof *r);
    const uint64_t left = len - *at - sizeof *r;
    if (r->kind < 1 || r->kind >= RX_TRACE_KINDS_ || r->size > left || rx_trace_padded(r->size) > left) return -1;
    *payload = buf + *at + sizeof *r;
    *at += sizeof *r + rx_trace_padded(r->size);
    return 1;
}
#endif
