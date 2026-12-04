/* The renderer process split: the control arena's layout, shared by the game process, the renderer process and the
   builder that makes the arena. Everything in it is an offset from the arena's start (each side maps it at its own
   address) and every field is read as hostile: the other side may be a hijacked process writing anything at any time.

   The arena:  header page | shared-state pages (rp_state) | input pages (rp_input.h) | 128 call slots |
               128 inline payloads of 64 KB

   A slot is one logical thread split across the two processes: the thread that claimed it (its owner) and its twin on
   the other side. Its state word says who holds the turn: a sequence (for futex wake-ups), the side the message is
   for, and its kind (idle, a call, a call's answer). Only the side a message is for changes the state next, so one
   message buffer per slot carries both directions and any depth of nesting.
   The design: the renderer-process plan, section 5 (the transport). */
#ifndef RP_SHARED_H
#define RP_SHARED_H

#include "rp_inval.h"
#include <stddef.h>
#include <stdint.h>

#define RP_MAGIC 0x31505852u   /* "RXP1" */
#define RP_VERSION 1u
#define RP_PAGE 4096u
#define RP_SLOTS 128u
#define RP_SLOT_MASK (RP_SLOTS - 1u)
#define RP_ARGS 8
#define RP_SLOT_PAYLOAD (64u * 1024u)

/* the sides: 0 the game (proxy), 1 the renderer (stub) */
#define RP_SIDE_GAME 0
#define RP_SIDE_RENDER 1

/* the state word: seq << 4 | for-side << 3 | kind */
#define RP_K_IDLE 0u
#define RP_K_CALL 1u
#define RP_K_DONE 2u
#define RP_KIND_MASK 7u
#define RP_DIR_SHIFT 3
#define RP_SEQ_SHIFT 4
#define RP_STATE(seq, dir, kind) \
    ((uint32_t)((uint32_t)(seq) << RP_SEQ_SHIFT) | ((uint32_t)(dir) << RP_DIR_SHIFT) | (uint32_t)(kind))
#define RP_STATE_DIR(s) (((s) >> RP_DIR_SHIFT) & 1u)
#define RP_STATE_KIND(s) ((s) & RP_KIND_MASK)

/* the owner word: gen << 2 | side + 1; side bits 0 = free (the generation stays, so every claim is a new value) */
#define RP_OWNER_FREE(o) (((o) & 3u) == 0)
#define RP_OWNER(gen, side) ((uint32_t)((uint32_t)(gen) << 2) | (uint32_t)((side) + 1))
#define RP_OWNER_SIDE(o) ((int)((o) & 3u) - 1)

typedef struct rp_slot {
    uint32_t state;    /* futex word */
    uint32_t owner;
    uint32_t op;
    int32_t status;    /* an answer's result */
    uint32_t off;      /* the payload: off and len inside this slot's 64 KB, both checked by the reader */
    uint32_t len;
    uint64_t arg[RP_ARGS];
    /* each side: nonzero while its thread on this slot is on a CPU (serving, or spinning for the next message), 0 while
       it sleeps on the futex. A side waits by spinning only while the other side's is set: spinning for a peer that
       is asleep holds a CPU the peer, just woken, may need (a busy machine: 100 us and more a round trip) */
    uint32_t awake[2];
    uint8_t pad_[128 - 24 - 8 * RP_ARGS - 8];
} rp_slot;

typedef struct rp_header {
    uint32_t magic;
    uint32_t version;
    uint64_t layout_hash;
    uint64_t size;
    uint32_t slots;
    uint32_t slot_payload;
    uint32_t gone[2];        /* side N is gone: set by the builder when it dies, or by N itself when it closes */
    uint32_t door[2];        /* bumped (futex word) when the other side claims a slot: side N starts a twin */
    uint32_t attached[2];
    uint64_t calls_hash[2];  /* each side's call table (rp_calls.def's hash): both must agree */
} rp_header;

/* The shared-state page (the plan's S crossings): values one side publishes and the other reads in place, never a call.
   Each is a monotonic counter or a generation, published with an atomic max, so a torn or stale read is only an older value:
   the renderer's (rp_stub.c) after every call it serves and from its publisher thread; the game's (rp_game.c) before every
   call it makes. A hostile writer can only make a value wrong, which the reader treats as it treats a stale one. */
#define RP_STATE_PAGES 16u
#define RP_CAP_RANGES 64u   /* the captured ranges published (rp_state cap_ranges); more: the game does not scan first */
#define RP_MARKS 15360u   /* the marks' ring: pages the renderer wrote (MkwVkHost.mark_written), page + 1 each */
typedef struct rp_state {
    uint64_t fence;       /* renderer: MkwVkRenderer.nvn_fence (= nvn_pushed) */
    uint64_t replayed;    /* renderer: MkwVkRenderer.nvn_replayed */
    uint64_t maps_gen;    /* game: MkwVkHost.maps_generation */
    uint64_t serving;     /* renderer: nonzero once mkwvk_init answered and the calls are served */
    /* the marks' ring: the renderer reserves at head (a compare-exchange) and writes the entry; the game takes entries
       from tail on, each until one not written yet, before it collects the written pages (rp_custom.c) */
    uint64_t mark_head, mark_tail;
    /* single key presses for MkwVkHost.take_key_press: the game ORs MKW_VK_KEY_PRESS_* in, the renderer takes them */
    uint8_t key_press[256];
    uint32_t marks[RP_MARKS];
    /* renderer: nonzero once the game may answer nvn_invalidate_quick itself, from the marks' copies (RP_QMARKS_OFF) */
    uint64_t quick_local;
    /* renderer: capabilities and renderer_status published (RP_PUB_OFF), a sequence lock: odd while they are written, 0
       before the first. pub_want, game: what it asked for (bit 0 capabilities, bit 1 renderer_status); the renderer
       publishes only those */
    uint64_t pub_seq, pub_want;
    int64_t caps_ret, status_ret;
    /* game: what the renderer reads each present (MkwVkHost.slept_ns, main_thread_times, and the generations of
       game_post_passes, game_world_draws, game_program_hooks: the lists cross only when theirs moved), published before
       each nvn_present under present_seq (a sequence lock as pub_seq). mt_want, renderer: main_thread_times asked */
    uint64_t present_seq, mt_want;
    int64_t slept[2], mt[4], mt_ret;
    uint64_t list_gen[3];
    /* game: MkwVkHost.mods_state's two values, with the present's (present_seq); text_seq moves on with each character or
       composition the window's thread hands the game (the renderer's take_text skips a repeated "no field" while it
       stays). renderer: startup_view's answer, published as the rest (pub_seq, pub_want bit 2; jitter_sample bit 3) */
    uint64_t mods_prompt, mods_changed, text_seq;
    int64_t view_ret;
    /* renderer: odd from a collection of the written pages (MkwVkHost.collect_written) until its marks are set again
       (mark_written(NULL, 0)); the captured ranges as a submit's capture last asked for them (collect_written_in),
       under cap_seq (a sequence lock), cap_gen moved on with each change. The game scans those ranges itself before a
       submit and sends the pages with it (rp_custom.c precollect), unsure when collect_seq moved meanwhile */
    uint64_t collect_seq, cap_seq, cap_gen, cap_n;
    uint64_t cap_ranges[RP_CAP_RANGES][2];
    /* game, with the present's values (present_seq): MkwVkHost.pad_raw and aspect_ratio (its float's bits) */
    uint64_t pad_raw, aspect_bits;
    /* game: nonzero once its write marks are the control arena's (RP_DIRTY_OFF: mapped over its module's table) */
    uint64_t dirty_shared;
    /* game, with dirty_shared: the table's start within its page (dirty_delta), and the marks [dirty_lo, dirty_hi)
       shared, the whole pages inside it; the marks outside them the game keeps, which the renderer asks for by call */
    uint64_t dirty_delta, dirty_lo, dirty_hi;
} rp_state;

#define RP_STATE_OFF RP_PAGE
/* The window's input, published by the renderer's process for the game (gpu/proc/rp_input.h: phase 4) */
#define RP_INPUT_PAGES 16u
#define RP_INPUT_OFF (RP_STATE_OFF + RP_STATE_PAGES * RP_PAGE)
#define RP_SLOTS_OFF (RP_INPUT_OFF + RP_INPUT_PAGES * RP_PAGE)
#define RP_PAYLOAD_OFF (RP_SLOTS_OFF + RP_SLOTS * (uint32_t)sizeof(rp_slot))
/* after the payloads: invalidate_quick's marks, copied by the renderer as it sets them (gpu/vk/page_marks.h), a bit a page
   below 512 GB each: the pages ever written back, the pages of a binding write-back learning ever followed (guest pages),
   the pages of a texture the GPU wrote ever listed (GPU pages). Read by the game (rp_custom.c), never written by it */
#define RP_QMARK_BYTES ((size_t)1 << 24)
#define RP_QMARKS_OFF ((size_t)RP_PAYLOAD_OFF + (size_t)RP_SLOTS * RP_SLOT_PAYLOAD)
/* after the marks: what the renderer publishes for the game to read in place (rp_state pub_seq): LsCapabilities at 0,
   LsRendererStatus at RP_PUB_STATUS */
#define RP_PUB_OFF (RP_QMARKS_OFF + 3 * RP_QMARK_BYTES)
#define RP_PUB_BYTES ((size_t)1 << 16)
#define RP_PUB_STATUS ((size_t)40960)
#define RP_PUB_VIEW ((size_t)45056)
#define RP_PUB_JITTER ((size_t)49152)
/* after them: the slow invalidate's state and the game's notes (rp_inval.h) */
#define RP_INV_OFF (RP_PUB_OFF + RP_PUB_BYTES)
#define RP_INV_BYTES ((size_t)2 << 20)
/* after it: the GPU-mapped guest ranges the game publishes (rp_ranges, from hos_gpu_guest_ranges, at each call whose
   maps generation moved), and then the game's write marks themselves (builder/rt's a64_dirty: a byte a guest page),
   mapped by the game over its module's own table at its load, so the renderer collects, captures and marks again
   in place, under its own lock, as in one process */
#define RP_RANGES_MAX 4096u
#define RP_RANGES_OFF (RP_INV_OFF + RP_INV_BYTES)
#define RP_RANGES_BYTES ((size_t)128 << 10)
#define RP_DIRTY_OFF (RP_RANGES_OFF + RP_RANGES_BYTES)
#define RP_DIRTY_BYTES ((size_t)128 << 20)   /* builder/rt/a64_config.h A64_DIRTY_PAGES: a byte a page */
/* (a page more: the module's table need not start on a page. Its byte i is at RP_DIRTY_OFF + dirty_delta + i, so the
   whole pages inside it map from the arena at offsets that are pages; the partial pages at its two ends stay the
   game's own: rp_state dirty_lo, dirty_hi) */
#define RP_DIRTY_REGION (RP_DIRTY_BYTES + 4096)
#define RP_ARENA_SIZE (RP_DIRTY_OFF + RP_DIRTY_REGION)
typedef struct rp_ranges {
    uint64_t seq;   /* game: a sequence lock (odd while written; 0 none yet) */
    uint64_t n;
    uint64_t pad_[6];
    uint64_t r[RP_RANGES_MAX][2];   /* [lo, hi) guest addresses, page-aligned, sorted */
} rp_ranges;
_Static_assert(sizeof(rp_ranges) <= RP_RANGES_BYTES, "the ranges fit their region");

_Static_assert(sizeof(rp_slot) == 128, "a slot is two cache lines");
_Static_assert(sizeof(rp_header) <= RP_PAGE, "the header fits its page");
_Static_assert(sizeof(rp_state) <= RP_STATE_PAGES * RP_PAGE, "the shared state fits its pages");
_Static_assert((RP_SLOTS & RP_SLOT_MASK) == 0, "the slot count is a power of two");
_Static_assert(RP_PAYLOAD_OFF % RP_PAGE == 0, "payloads start on a page");

/* What both sides and the builder must agree on: any change to the layout changes it. */
static inline uint64_t rp_layout_hash(void) {
    const uint64_t v[] = {
        RP_MAGIC, RP_VERSION, RP_PAGE, RP_SLOTS, RP_ARGS, RP_SLOT_PAYLOAD, RP_STATE_OFF, RP_SLOTS_OFF, RP_PAYLOAD_OFF,
        RP_ARENA_SIZE, RP_DIR_SHIFT, RP_SEQ_SHIFT,
        sizeof(rp_slot), offsetof(rp_slot, state), offsetof(rp_slot, owner), offsetof(rp_slot, op),
        offsetof(rp_slot, status), offsetof(rp_slot, off), offsetof(rp_slot, len), offsetof(rp_slot, arg),
        sizeof(rp_header), offsetof(rp_header, layout_hash), offsetof(rp_header, size), offsetof(rp_header, slots),
        offsetof(rp_header, gone), offsetof(rp_header, door), offsetof(rp_header, attached),
        offsetof(rp_header, calls_hash),
        sizeof(rp_state), offsetof(rp_state, fence), offsetof(rp_state, replayed), offsetof(rp_state, maps_gen),
        offsetof(rp_state, serving), RP_STATE_PAGES, RP_MARKS, offsetof(rp_state, mark_head),
        offsetof(rp_state, mark_tail), offsetof(rp_state, key_press), offsetof(rp_state, marks),
        offsetof(rp_state, quick_local), RP_QMARK_BYTES, RP_QMARKS_OFF,
        RP_INPUT_OFF, RP_INPUT_PAGES,
        offsetof(rp_state, pub_seq), offsetof(rp_state, pub_want), offsetof(rp_state, caps_ret),
        offsetof(rp_state, status_ret), offsetof(rp_state, present_seq), offsetof(rp_state, mt_want),
        offsetof(rp_state, slept), offsetof(rp_state, mt), offsetof(rp_state, mt_ret), offsetof(rp_state, list_gen),
        RP_PUB_OFF, RP_PUB_BYTES, RP_PUB_STATUS, RP_INV_OFF, RP_INV_BYTES, sizeof(rp_inval), RP_INV_NOTES, RP_INV_WB,
        offsetof(rp_inval, notes), offsetof(rp_inval, wb), sizeof(rp_inv_note), sizeof(rp_inv_wb),
        offsetof(rp_state, mods_prompt), offsetof(rp_state, mods_changed), offsetof(rp_state, text_seq),
        offsetof(rp_state, view_ret), RP_PUB_VIEW, RP_PUB_JITTER,
        offsetof(rp_state, collect_seq), offsetof(rp_state, cap_seq), offsetof(rp_state, cap_gen),
        offsetof(rp_state, cap_n), offsetof(rp_state, cap_ranges), RP_CAP_RANGES,
        offsetof(rp_state, pad_raw), offsetof(rp_state, aspect_bits), offsetof(rp_state, dirty_shared),
        RP_RANGES_MAX, RP_RANGES_OFF, RP_RANGES_BYTES, RP_DIRTY_OFF, RP_DIRTY_BYTES, offsetof(rp_ranges, r),
        offsetof(rp_state, dirty_delta), offsetof(rp_state, dirty_lo), offsetof(rp_state, dirty_hi), RP_DIRTY_REGION,
    };
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++)
        for (int b = 0; b < 8; b++) h = (h ^ ((v[i] >> (8 * b)) & 0xff)) * 0x100000001b3ull;
    return h;
}

#endif
