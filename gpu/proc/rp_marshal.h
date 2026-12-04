/* The renderer process split's marshalling (phase 3): what the code generated from gpu/vk/rp_calls.def
   (scripts/gen_rp_calls.py -> rp_calls_gen.c) and the hand-written halves of the odd members (rp_custom.c) are built on.

   A call's arguments are written into a payload (rp_wr), each in the order of its member's arguments, and read back on
   the other side (rp_rd) from the transport's private copy: copy, then check, then use. Every field is bounded: a word is
   8 bytes, bytes are a length then the bytes (16-byte aligned), a string is bytes that end in their only checked NUL.
   A pointer into memory both processes map at the same address (the guest window, the render arena) passes as its
   address and is range-checked where it arrives; anything else is copied.

   Payloads over a slot's 64 KB go in pieces: RP_OP_PUT calls before the call (the other side's twin keeps them, per
   thread), and RP_OP_GET calls after it for an answer that did not fit (kept by the side that answered, per thread).
   Nothing larger than RP_BIG_MAX crosses.

   Structured data with pointers inside (the game side's lists: UI frames, world layers, effects, settings rows) crosses
   as a blob: the struct, then each array it points at, in one canonical order, each pointer field holding its region's
   offset + 1. The reader requires each region at exactly the next offset in that order (so no two overlap and none
   overlaps a struct already checked), bounds every count, then turns the offsets into pointers in its own copy
   (rpb_take). */
#ifndef RP_MARSHAL_H
#define RP_MARSHAL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rp_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RP_BIG_MAX (512u << 20)    /* the largest payload or answer, pieces and all */
#define RP_STR_MAX (1u << 20)      /* the longest string argument */

/* the ops both sides serve, before the generated ones */
enum { RP_OP_PUT = 0, RP_OP_GET = 1 };

/* a request's arg[0]: its payload is inline (0) or was sent before it by RP_OP_PUT (1, arg[1] its length) */
enum { RP_REQ_INLINE = 0, RP_REQ_STAGED = 1 };

_Static_assert(sizeof(void *) == 8, "the split is 64-bit only: a pointer is a payload word");

/* ---- writing ---- */
typedef struct rp_wr {
    uint8_t *p;
    size_t len, cap;
    int bad;   /* out of memory or over RP_BIG_MAX: the call is not made */
} rp_wr;

void rp_wr_init(rp_wr *w);
void rp_wr_free(rp_wr *w);
size_t rp_wr_alloc(rp_wr *w, size_t n, size_t align);   /* n zero bytes at an aligned offset (returned) */
void rp_wr_u64(rp_wr *w, uint64_t v);
void rp_wr_bytes(rp_wr *w, const void *p, uint64_t n);   /* p NULL: none (read back as NULL) */
void rp_wr_str(rp_wr *w, const char *s);                  /* s NULL: none */
void rp_wr_strn(rp_wr *w, const char *s, size_t cap);     /* at most cap bytes of s, NUL-ended */
/* bytes, their data's offset returned (for an output the callee then fills in place: w->p moves until the last alloc) */
size_t rp_wr_bytes_at(rp_wr *w, const void *init, uint64_t n);

/* ---- reading (from a buffer of this side's own) ---- */
typedef struct rp_rd {
    const uint8_t *p;
    size_t len, at;
    int bad;   /* a field ran past the end, or failed its bounds */
} rp_rd;

static inline void rp_rd_init(rp_rd *r, const void *p, size_t len) {
    r->p = (const uint8_t *)p, r->len = len, r->at = 0, r->bad = 0;
}
uint64_t rp_rd_u64(rp_rd *r);
/* bytes: a pointer into the reader's buffer (16-byte aligned) or NULL for none; *n their count. More than max: bad */
const void *rp_rd_bytes(rp_rd *r, uint64_t *n, uint64_t max);
/* bytes that must be exactly n long (or none) */
const void *rp_rd_exact(rp_rd *r, uint64_t n);
/* a string: NUL-ended at its end, at most max bytes with it; NULL for none */
const char *rp_rd_str(rp_rd *r, uint64_t max);
/* 0 once every byte was read and nothing failed */
static inline int rp_rd_done(const rp_rd *r) { return r->bad || r->at != r->len; }

static inline uint64_t rp_f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float rp_u2f(uint64_t v) { uint32_t u = (uint32_t)v; float f; memcpy(&f, &u, 4); return f; }
static inline uint64_t rp_d2u(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline double rp_u2d(uint64_t v) { double d; memcpy(&d, &v, 8); return d; }

/* ---- memory both processes map at one address ---- */
typedef struct rp_mem {
    uint64_t guest_lo, guest_hi;   /* the guest window, [lo, hi) host addresses */
    int arena;                     /* the render arena is mapped here (render_arena_holds may be asked) */
} rp_mem;
extern rp_mem rp_shared_mem;      /* set by each side before its first call */
int rp_mem_holds(const rp_mem *m, uint64_t p, uint64_t n);
/* a pointer to n bytes that pass as their address when both sides map them, else as a copy */
void rp_wr_shared(rp_wr *w, const void *p, uint64_t n);
/* the same, always as a copy (a call the other side runs later: its bytes as they are now) */
void rp_wr_shared_copy(rp_wr *w, const void *p, uint64_t n);
/* the pointer back: the address once checked to lie in the guest window or the render arena, or the copy; NULL none */
const void *rp_rd_shared(rp_rd *r, uint64_t n);

/* ---- calls ---- */
typedef int (*rpx_fn)(void *user, rp_rd *in, rp_wr *out, int run);

/* A call: req's bytes (in pieces when large), the answer readable from *ans until this thread's next call. Returns
   RP_OK or the transport's error or the handler's status (negative: then the answer is empty). */
int rpx_call(rp_endpoint *ep, uint32_t op, const uint64_t extra[4], const rp_wr *req, rp_rd *ans);
/* the calls this side made, by op (the last counts every op past it): what crosses most, for the log */
#define RPX_COUNTED 256
extern uint64_t rpx_counts[RPX_COUNTED];
/* (diagnosis) wall ns in calls made, by op; ns in handlers served and their count, by the op served */
extern uint64_t rpx_call_ns[RPX_COUNTED], rpx_serve_ns[RPX_COUNTED], rpx_served[RPX_COUNTED];
/* An op's transport check (rp_op.check): the inline payload decoded without running, or a staged length bounded */
int rpx_check(const rp_msg *in, rpx_fn fn);
/* An op's handler (rp_op.fn): its payload (inline or the pieces put before it), decoded and run, the answer written
   (the part over a slot kept for RP_OP_GET) */
int rpx_serve(void *user, const rp_msg *in, rp_msg *out, rpx_fn fn);
/* the batch numbered seq dropped (its call refused unrun): set by the side that runs batches */
extern void (*rpx_dropped)(uint64_t seq);
void rpx_install_refused(void);   /* rp_on_refused passes a refused call's batch number to rpx_dropped */
/* One-way calls carried on the next call (arg[6]: the batch's length, its bytes before the call's own; arg[7]: with a
   batch its number, else the newest number given out, which the call may not run before). The game sets rpx_take_batch:
   given the call's endpoint, it moves its queue into *batch (rp_wr) and answers the number (0: nothing queued, *batch
   left empty) and in *newest the newest number. The renderer sets rpx_attached: run 0 checks the batch, run 1 waits
   until every earlier batch ran (min: the number that must have run), then runs it (batch NULL: only the wait) */
extern uint64_t (*rpx_take_batch)(rp_endpoint *ep, rp_wr *batch, uint64_t *newest);
extern int (*rpx_attached)(void *user, rp_rd *batch, uint64_t seq, uint64_t min, int run);
/* run at the end of each op this side serves (the renderer publishes its counters there) */
extern void (*rpx_after_serve)(void);
int rpx_op_put(void *user, const rp_msg *in, rp_msg *out);
int rpx_op_get(void *user, const rp_msg *in, rp_msg *out);
/* the extra words of the request being served (arg[2..5]: what a call passes beside its payload) */
uint64_t rpx_extra(int i);
/* this thread is done with ep (its slot freed) when it ends: called before a thread's first call */
void rpx_thread_hook(rp_endpoint *ep);

/* ---- what a call hands back by pointer ---- */
/* a string kept for the run (the same text: the same pointer). NULL stays NULL. Past 16 MB of them: "" */
const char *rpx_intern(const char *s);
typedef int (*rpb_unpack_fn)(uint8_t *base, size_t n);
/* bytes kept as the latest of (member, key): the same bytes as the latest: its pointer; else a new copy, checked and
   made pointers by unpack (NULL: plain bytes), the last RPX_KEEP_DEPTH of them alive. NULL when the check fails */
/* (enough for every caller in gpu/vk, audited for phase 3: the effects' passes, the program hooks and the world layer's
   draws and models are copied when their generation changes (fx_list.h, program_hooks::take, world_models::make); a UI
   frame and its output are used until the next ui_present (vk_ui.cpp); a settings row and a texture replacement's names are
   read inside the call that asked. What is kept for the run (settings snapshots, strings) is kept for good instead:
   rpx_keep_in, rpx_intern) */
#define RPX_KEEP_DEPTH 8
void *rpx_keep(uint32_t member, uint64_t key, const void *bytes, size_t n, rpb_unpack_fn unpack);
/* bytes kept for the run (a struct the receiver may keep a pointer to for good, as settings_apply's): the same bytes as
   the latest of (member, arg): its pointer; else a new copy, never freed. NULL stays NULL */
const void *rpx_keep_in(uint32_t member, int arg, const void *bytes, size_t n);

/* ---- blobs ---- */
typedef struct rp_bu {
    uint8_t *base;
    size_t n, cursor;
    int bad;
} rp_bu;
/* (packing) the region for a pointer field at field_off: count elements of elem bytes from src appended, the field set
   to its offset + 1 (0 for NULL); the region's offset, or (size_t)-1 when src is NULL */
size_t rpb_put(rp_wr *w, size_t field_off, const void *src, uint64_t count, size_t elem);
size_t rpb_put_str(rp_wr *w, size_t field_off, const char *s);
/* (unpacking) the pointer field at *field: its region checked to start at the cursor and hold count * elem bytes, the
   field made a pointer; the region's offset or (size_t)-1 for NULL */
size_t rpb_take(rp_bu *u, void *field, uint64_t count, size_t elem);
size_t rpb_take_str(rp_bu *u, void *field);
/* a count from fields of the blob's (each bounded: anything over RP_BIG_MAX is refused) */
static inline uint64_t rpb_mul(uint64_t a, uint64_t b) { return a && b > RP_BIG_MAX / a ? (uint64_t)RP_BIG_MAX + 1 : a * b; }
static inline uint64_t rpb_count(int64_t v) { return v < 0 ? 0 : (uint64_t)v; }

#ifdef __cplusplus
}
#endif

#endif
