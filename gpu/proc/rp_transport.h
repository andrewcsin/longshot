/* The renderer process split's transport: synchronous calls between the game process and the renderer process over
   the control arena (rp_shared.h), on twin threads, with nesting.

   - A thread's first rp_call claims a slot; the other side's listener starts a twin thread bound to it. The twin runs
     every call that thread makes, so each pair of twins is one logical thread (its locks, its thread-locals).
   - A thread waiting for an answer runs the calls its twin sends back (a call may call back before it answers), to
     RP_MAX_DEPTH levels on each side.
   - Wake-ups: a short spin, then futex on the slot's state word (Linux) or the slot's auto-reset event (Windows).
   - Death: a wait ends when the builder marks the peer gone (rp_arena_mark_gone), when the peer's process ends (a
     pidfd on Linux, a SYNCHRONIZE handle on Windows; checked at least every 100 ms), or when the peer breaks the
     protocol. It then returns RP_E_GONE (or RP_E_PROTO the first time), never hangs.
   - Hostile peer: every word read from the arena is copied once, then checked, then used. Slot numbers are masked,
     payload offsets and lengths bounded, op numbers checked against the table, then the op's own check
     (rp_op.check: the hook for the checks generated from rp_calls.def) runs on the copy before its handler.

   The op numbers are the caller's: each side has a table of the ops it serves. Nothing here knows the calls. */
#ifndef RP_TRANSPORT_H
#define RP_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#include "rp_shared.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RP_OK = 0,
    RP_E_GONE = -1,     /* the peer is gone (died, closed, or broke the protocol earlier) */
    RP_E_PROTO = -2,    /* the peer broke the protocol: the endpoint stops trusting it */
    RP_E_OP = -3,       /* (an answer's status) no such op on the side that got it */
    RP_E_CHECK = -4,    /* (an answer's status) the op's arguments failed its check */
    RP_E_TOO_BIG = -5,  /* a payload over RP_SLOT_PAYLOAD, or an answer over the caller's buffer */
    RP_E_DEPTH = -6,    /* nesting deeper than RP_MAX_DEPTH */
    RP_E_NOSLOT = -7,   /* all slots taken */
    RP_E_LAYOUT = -8,   /* the arena is not this build's layout, or the two sides' call tables differ */
    RP_E_SYS = -9,      /* a system call failed (thread, memory) */
};

#define RP_MAX_DEPTH 16

/* A call or an answer. For a call `data`/`len` is the payload sent. For an answer the caller gives `data`/`cap`, the
   buffer that receives up to `cap` bytes, and gets `len`. In a handler `in->data` is the handler's own copy, and
   `out->data` a buffer of `out->cap` (RP_SLOT_PAYLOAD) bytes for the answer's payload. */
typedef struct rp_msg {
    uint32_t op;
    int32_t status;
    uint64_t arg[RP_ARGS];
    void *data;
    uint32_t len;
    uint32_t cap;
} rp_msg;

/* A handler's return value becomes the answer's status. */
typedef int (*rp_handler_fn)(void *user, const rp_msg *in, rp_msg *out);
/* The per-op check (generated from rp_calls.def): 0 accepts. Runs on the copy, before the handler. */
typedef int (*rp_check_fn)(const rp_msg *in);

typedef struct rp_op {
    rp_handler_fn fn;      /* NULL: no such op */
    rp_check_fn check;     /* NULL: none beyond max_len */
    uint32_t max_len;      /* the largest payload the op takes (0: none) */
} rp_op;

/* The wake-up objects, made by the builder and given to both sides (Windows: unnamed auto-reset events, inherited or
   duplicated into each process; slot_ev[s][i] is what side s waits on for slot i). Unused on Linux. */
typedef struct rp_wake {
    void *slot_ev[2][RP_SLOTS];
    void *door_ev[2];
} rp_wake;

/* (Windows) rp_role.h RP_ENV_WAKE's text, "0x..,0x..": door_ev[0], door_ev[1], slot_ev[0][0..], slot_ev[1][0..], all
   RP_SLOTS * 2 + 2 of them, none zero. 0 when it parses whole, else RP_E_LAYOUT (w then all zero). */
int rp_wake_parse(const char *text, rp_wake *w);
/* The same from an array in that order (rp_role_handles.wake) */
void rp_wake_from(void *const *flat, rp_wake *w);

typedef struct rp_config {
    void *arena;
    size_t size;
    int side;                 /* RP_SIDE_GAME or RP_SIDE_RENDER */
    const rp_op *ops;         /* the ops this side serves */
    uint32_t n_ops;
    void *user;               /* passed to handlers */
    uint64_t calls_hash;      /* this side's call table hash: the two must be equal (0: not checked) */
    int64_t spin_ns;          /* spin before sleeping; < 0: the default (50 us with 6 or more cores, else none) */
    intptr_t peer;            /* the peer's process: a pidfd (Linux, -1: none), a SYNCHRONIZE handle (Windows, 0) */
    const rp_wake *wake;      /* Windows: required; Linux: ignored */
    void (*twin_begin)(void *user, uint32_t slot);   /* on each twin thread, before its first call */
    void (*twin_end)(void *user, uint32_t slot);
} rp_config;

typedef struct rp_endpoint rp_endpoint;

/* The builder: the arena's size, and its header written over zeroed memory. */
size_t rp_arena_size(void);
int rp_arena_init(void *arena, size_t size);
/* The builder: `side` is gone (its process ended). Sets the flag and wakes every waiter of both sides. */
void rp_arena_mark_gone(void *arena, int side, const rp_wake *wake);

int rp_endpoint_open(const rp_config *cfg, rp_endpoint **out);
/* Clean shutdown: frees this side's slots (the peer's twins end), marks this side gone, ends and joins this side's
   twins and listener. No thread of this side may be inside rp_call. */
void rp_endpoint_close(rp_endpoint *ep);

/* A synchronous call on the calling thread's slot (claimed on first use). Returns RP_OK with `rep` filled (rep may
   be NULL to take no payload), or a negative RP_E_*. A call made from inside a handler goes back to the twin that
   called it. */
int rp_call(rp_endpoint *ep, const rp_msg *req, rp_msg *rep);
/* The calling thread is done with the transport: its slot is freed and the peer's twin ends. */
void rp_thread_end(rp_endpoint *ep);
/* The peer broke the protocol outside the transport (a shared table it left torn for good): calls fail from now on, as
   after a broken message. */
void rp_endpoint_break(rp_endpoint *ep);
/* Nonzero once calls can only fail: the peer gone, broken, or this endpoint closing. */
int rp_peer_gone(rp_endpoint *ep);
/* The arena's shared-state page (rp_shared.h rp_state): read and written with atomics, every value hostile. */
rp_state *rp_endpoint_state(rp_endpoint *ep);
/* A twin of a slot that had a message within the last 2 ms spins this long for the next one (0, the default: off) */
void rp_endpoint_hot_spin(rp_endpoint *ep, int64_t ns);
/* Called (when set) on the serving thread for a request refused before its handler ran (an unknown op, too long, its
   check failed) */
extern void (*rp_on_refused)(const rp_msg *in);
/* The slot the calling thread holds or serves (twins), or -1. */
int rp_thread_slot(rp_endpoint *ep);

const char *rp_error_name(int code);
/* (diagnosis) this process's waits that went to sleep: [0] for an answer, [1] a twin's for a call, [2] the door */
extern uint64_t rp_sleeps[3];

#ifdef __cplusplus
}
#endif

#endif
