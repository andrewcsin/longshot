/* The renderer process split's input pages (the render-process plan, 7.3; phase 4): the window lives in the renderer's
   process (gpu/proc/rp_window.c, host/posix/display_sdl.c built a second time), and what the game read of it in one
   process it reads here, in the control arena's pages at RP_INPUT_OFF (rp_shared.h):

   - the window's state, renderer -> game, copied whole at each turn of the window's loop: the keys held
     (hos_posix_keys), the focus, the screen's size and fullscreen (hos_posix_window), the control bridge's held key, the
     captured mouse's motion (added by the renderer, taken by the game with an exchange) and the monitors (a seqlock);
   - the policy's inputs, game -> renderer: whether the keyboard counts (nn_hid.c hos_keyboard_counts), the player's last
     input (hos_player_input_ns), the picture's shape for the window's first size (hos_aspect_ratio);
   - two rings of events, in order: renderer -> game (focus changes, single presses for the game's own latch, Restart
     now, the window closed, toggles let go, a dropped key's note); game -> renderer (the control bridge's keys and
     pointer, the game's first frame).

   Both sides read the other's fields as hostile (a hijacked game writes anything at any time, the renderer is lighter
   sandboxed): every value is bounded where it is used, a ring's entry is copied before it is read, an unknown kind is
   dropped. A torn read only gives an older or a wrong value, never a read outside these pages. */
#ifndef RP_INPUT_H
#define RP_INPUT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rp_shared.h"

#define RP_INPUT_MAGIC 0x4e495052u   /* "RPIN" */
#define RP_IN_RING 256u               /* entries a ring (a power of two) */
#define RP_IN_MONITORS 64             /* host/fullscreen_monitor.h HOS_MONITOR_MAX */

/* rp_input.window: the renderer's window */
enum { RP_WINDOW_WAIT = 0, RP_WINDOW_UP = 1, RP_WINDOW_NONE = 2 };

/* renderer -> game */
enum {
    RP_EV_FOCUS = 1,       /* a: 1 focused, 0 not: the game clears its toggles on a loss and wakes Pause in background */
    RP_EV_KEY = 2,         /* a: a virtual key pressed, b: MKW_VK_KEY_PRESS_* (the game's own latch, hos_key_take_presses) */
    RP_EV_KB_DROPPED = 3,  /* a key the Keyboard row dropped (nn_hid.c hos_keyboard_note_dropped) */
    RP_EV_RESTART = 4,     /* the Insert menu's Restart now (host/hos_close.c hos_restart_ask), a CLOSE follows */
    RP_EV_CLOSE = 5,       /* the window closed or the menu's Quit: the game ends as on its own window's close */
    RP_EV_TOGGLES = 6,     /* the Insert menu opened: the held toggles let go (nn_hid.c hos_input_clear_toggles) */
    RP_EV_KINDS
};
/* game -> renderer */
enum {
    RP_RQ_KEY = 1,          /* a: an SDL scancode the control bridge pressed (hos_display_push_key) */
    RP_RQ_POINTER = 2,      /* a: action, b: x, c: y, d: button (hos_display_pointer) */
    RP_RQ_FIRST_FRAME = 3,  /* the game's first frame: a window the launcher manages is shown (hos_display_first_frame) */
    /* (Windows: the game's menus' mouse, host/display.c, whose window is the renderer's when split) */
    RP_RQ_GAME_MENU = 4,       /* a frame of one of the game's menus with the mouse (hos_mouse_game_menu) */
    RP_RQ_GAME_MENU_GONE = 5,  /* frames go on with none (hos_mouse_game_menu_gone) */
    RP_RQ_WHEEL_TAKE = 6,      /* a screen takes the wheel alone (hos_mouse_wheel_take): its notches added to gm_wheel */
    RP_RQ_GM_POINTER = 7,      /* the menus' pointer read (hos_mouse_game_pointer): taken there, published in gm_ptr */
    RP_RQ_KINDS
};

typedef struct rp_in_event {
    uint32_t seq;   /* the entry's turn + 1, stored last (release): the reader takes it only when it is its turn's */
    uint32_t kind;
    int32_t a, b, c, d;
} rp_in_event;

/* Several writers (each reserves its entry with a compare-exchange), one reader. A full ring drops what comes. */
typedef struct rp_in_ring {
    uint32_t head, tail, dropped, pad_;
    rp_in_event ev[RP_IN_RING];
} rp_in_ring;

typedef struct rp_in_monitor {   /* gpu/vk/vk_api.h MkwVkMonitor, its fields */
    char id[512];
    char name[256];
    int32_t width, height, flags;
} rp_in_monitor;

typedef struct rp_input {
    uint32_t magic;          /* renderer: RP_INPUT_MAGIC once it publishes, after size */
    uint32_t size;           /* renderer: sizeof(rp_input) (both sides are built together: a mismatch is refused) */
    uint32_t window;         /* renderer: RP_WINDOW_* */
    uint32_t wake;           /* renderer: bumped (a futex word) when it published or posted */
    /* ---- renderer -> game ---- */
    uint8_t keys[256];       /* hos_posix_keys: 1 held */
    int32_t win[5];          /* hos_posix_window: focused, screen width, screen height, fullscreen, a pop-out focused */
    int32_t pad_win_;
    int32_t bridge_held;     /* hos_posix_bridge_held */
    int32_t mouse_dx, mouse_dy, mouse_captured;   /* the captured mouse (display_sdl.c's): the game takes dx and dy */
    /* the window in front, as the game's readers see it (host/hos.h hos_foreground_ours): -1 none, 0 another's, 1 this
       window's process's; front_overlay: the other's is a tool or no-activate window (an overlay over the game) */
    int32_t front, front_overlay;
    /* (Windows) the game's menus' mouse: gm_mouse, one of them has it (hos_mouse_in_game_menu); gm_wheel, notches for
       hos_mouse_wheel_take (added by the renderer, taken by the game); gm_ptr, hos_mouse_game_pointer's last answer
       {result, x, y, w, h, pressed, wheel} under gm_seq (odd while written; each answer a new even value) */
    int32_t gm_mouse, gm_wheel;
    uint32_t gm_seq;
    int32_t gm_ptr[7];
    uint32_t mon_seq;        /* odd while the monitors are written */
    int32_t mon_count;
    float screen_ratio;      /* the main monitor's width over height, 0 none (host/hos_main.c hos_screen_ratio) */
    uint32_t pad0_;
    /* ---- game -> renderer ---- */
    int32_t keyboard_counts; /* hos_keyboard_counts(0) + 1; 0: not said yet (the row's default, On, then) */
    float aspect_ratio;      /* hos_aspect_ratio: the picture's shape the window's first size takes (0 none) */
    int64_t player_input_ns; /* hos_player_input_ns: the pads' or keys' last use (the cursor hides) */
    uint32_t game_wake;      /* bumped when the game posted a request */
    uint32_t pad1_;
    rp_in_ring events;       /* renderer -> game */
    rp_in_ring requests;     /* game -> renderer */
    rp_in_monitor monitors[RP_IN_MONITORS];
} rp_input;

_Static_assert(sizeof(rp_input) <= RP_INPUT_PAGES * RP_PAGE, "the input fits its pages");
_Static_assert((RP_IN_RING & (RP_IN_RING - 1)) == 0, "a ring's size is a power of two");

/* The input pages of a control arena mapped at `arena` (`size` bytes): NULL when it is too small */
static inline rp_input *rp_input_of(void *arena, size_t size) {
    return arena && size >= (size_t)RP_INPUT_OFF + sizeof(rp_input) ? (rp_input *)((uint8_t *)arena + RP_INPUT_OFF)
                                                                       : NULL;
}

/* An event posted on `r`: 0 when the ring is full (counted in dropped) or the kind is not one. The ring is shared with
   the other process, which may move its ends at will: a head that will not take this post within RP_IN_TRIES is a full
   ring all the same */
#define RP_IN_TRIES 4096
static inline int rp_in_post(rp_in_ring *r, uint32_t kind, int32_t a, int32_t b, int32_t c, int32_t d) {
    uint32_t h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    for (int tries = 0;; tries++) {
        if (tries == RP_IN_TRIES) {
            __atomic_fetch_add(&r->dropped, 1, __ATOMIC_RELAXED);
            return 0;
        }
        const uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
        if (h - t >= RP_IN_RING) {
            __atomic_fetch_add(&r->dropped, 1, __ATOMIC_RELAXED);
            return 0;
        }
        if (__atomic_compare_exchange_n(&r->head, &h, h + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    }
    rp_in_event *e = &r->ev[h & (RP_IN_RING - 1)];
    __atomic_store_n(&e->kind, kind, __ATOMIC_RELAXED);
    __atomic_store_n(&e->a, a, __ATOMIC_RELAXED);
    __atomic_store_n(&e->b, b, __ATOMIC_RELAXED);
    __atomic_store_n(&e->c, c, __ATOMIC_RELAXED);
    __atomic_store_n(&e->d, d, __ATOMIC_RELAXED);
    __atomic_store_n(&e->seq, h + 1, __ATOMIC_RELEASE);
    return 1;
}

/* The next event on `r` copied to *out (the one reader's): 0 when there is none yet. An entry is the reader's only when
   its seq says its turn: one written for another turn, or not written yet, ends the take until it is */
static inline int rp_in_take(rp_in_ring *r, rp_in_event *out) {
    const uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    rp_in_event *e = &r->ev[t & (RP_IN_RING - 1)];
    if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) != t + 1) return 0;
    out->seq = t + 1;
    out->kind = __atomic_load_n(&e->kind, __ATOMIC_RELAXED);
    out->a = __atomic_load_n(&e->a, __ATOMIC_RELAXED);
    out->b = __atomic_load_n(&e->b, __ATOMIC_RELAXED);
    out->c = __atomic_load_n(&e->c, __ATOMIC_RELAXED);
    out->d = __atomic_load_n(&e->d, __ATOMIC_RELAXED);
    __atomic_store_n(&r->tail, t + 1, __ATOMIC_RELEASE);
    return 1;
}

/* ---- the window's state ---- */

/* renderer: the window's state as display_sdl.c keeps it */
static inline void rp_in_publish_state(rp_input *in, const volatile uint8_t keys[256], const volatile int win[5],
                                       int bridge_held) {
    for (int i = 0; i < 256; i++) __atomic_store_n(&in->keys[i], keys[i] ? 1 : 0, __ATOMIC_RELAXED);
    for (int i = 0; i < 5; i++) __atomic_store_n(&in->win[i], (int32_t)win[i], __ATOMIC_RELAXED);
    __atomic_store_n(&in->bridge_held, bridge_held ? 1 : 0, __ATOMIC_RELEASE);
}

/* game: the same, read into its own copies (host/posix/display_sdl.c's arrays, which win32_posix.c and nn_hid.c read) */
static inline void rp_in_read_state(rp_input *in, volatile uint8_t keys[256], volatile int win[5],
                                    volatile int *bridge_held) {
    for (int i = 0; i < 256; i++) keys[i] = __atomic_load_n(&in->keys[i], __ATOMIC_RELAXED) ? 1 : 0;
    for (int i = 0; i < 5; i++) {
        int32_t v = __atomic_load_n(&in->win[i], __ATOMIC_RELAXED);
        if (i == 0 || i == 3 || i == 4) v = v != 0;
        else if (v < 0 || v > 65536) v = 0;   /* (a screen's size: bounded) */
        __atomic_store_n(&win[i], v, __ATOMIC_RELAXED);
    }
    __atomic_store_n(bridge_held, __atomic_load_n(&in->bridge_held, __ATOMIC_ACQUIRE) != 0, __ATOMIC_RELEASE);
}

/* renderer: the monitors (count bounded to RP_IN_MONITORS) */
static inline void rp_in_publish_monitors(rp_input *in, const rp_in_monitor *list, int count, float screen_ratio) {
    if (count < 0) count = 0;
    if (count > RP_IN_MONITORS) count = RP_IN_MONITORS;
    const uint32_t s = __atomic_load_n(&in->mon_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&in->mon_seq, s | 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(in->monitors, list, (size_t)count * sizeof *list);
    __atomic_store_n(&in->mon_count, count, __ATOMIC_RELAXED);
    __atomic_store(&in->screen_ratio, &screen_ratio, __ATOMIC_RELAXED);
    __atomic_store_n(&in->mon_seq, (s | 1u) + 1u, __ATOMIC_RELEASE);
}

/* game: the monitors copied out, each string ended inside its field; their count, or -1 while the renderer writes them
   (ask again) */
static inline int rp_in_read_monitors(rp_input *in, rp_in_monitor *out, int cap, float *screen_ratio) {
    const uint32_t s = __atomic_load_n(&in->mon_seq, __ATOMIC_ACQUIRE);
    if (s & 1u) return -1;
    int n = __atomic_load_n(&in->mon_count, __ATOMIC_RELAXED);
    if (n < 0) n = 0;
    if (n > RP_IN_MONITORS) n = RP_IN_MONITORS;
    if (n > cap) n = cap;
    memcpy(out, in->monitors, (size_t)n * sizeof *out);
    float r;
    __atomic_load(&in->screen_ratio, &r, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&in->mon_seq, __ATOMIC_RELAXED) != s) return -1;
    for (int i = 0; i < n; i++) {
        out[i].id[sizeof out[i].id - 1] = 0, out[i].name[sizeof out[i].name - 1] = 0;
        if (out[i].width < 0 || out[i].width > 65536 || out[i].height < 0 || out[i].height > 65536)
            out[i].width = out[i].height = 0;
    }
    if (!(r > 0.1f && r < 10.0f)) r = 0.0f;
    if (screen_ratio) *screen_ratio = r;
    return n;
}

/* ---- the captured mouse: the renderer adds what it moved, the game takes it ---- */
static inline void rp_in_mouse_add(rp_input *in, int32_t dx, int32_t dy) {
    __atomic_fetch_add(&in->mouse_dx, dx, __ATOMIC_RELAXED);
    __atomic_fetch_add(&in->mouse_dy, dy, __ATOMIC_RELAXED);
}
static inline int rp_in_mouse_take(rp_input *in, int32_t *dx, int32_t *dy) {
    *dx = __atomic_exchange_n(&in->mouse_dx, 0, __ATOMIC_RELAXED);
    *dy = __atomic_exchange_n(&in->mouse_dy, 0, __ATOMIC_RELAXED);
    return __atomic_load_n(&in->mouse_captured, __ATOMIC_RELAXED) != 0;
}

/* ---- the window in front ---- */
static inline void rp_in_publish_front(rp_input *in, int front, int overlay) {
    __atomic_store_n(&in->front_overlay, overlay ? 1 : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&in->front, front < 0 ? -1 : front ? 1 : 0, __ATOMIC_RELEASE);
}
/* game: -1 none, 0 another's, 1 the game's (the renderer's window); *overlay as hos_foreground_ours says it */
static inline int rp_in_front(rp_input *in, int *overlay) {
    const int32_t f = __atomic_load_n(&in->front, __ATOMIC_ACQUIRE);
    const int v = f < 0 ? -1 : f ? 1 : 0;
    if (overlay) *overlay = v == 0 && __atomic_load_n(&in->front_overlay, __ATOMIC_RELAXED) != 0;
    return v;
}

/* ---- the game's menus' pointer (Windows): the renderer's answer, the game's take ---- */
static inline void rp_in_publish_gm_pointer(rp_input *in, const int32_t ans[7]) {
    const uint32_t s = __atomic_load_n(&in->gm_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&in->gm_seq, s | 1u, __ATOMIC_RELAXED);   /* (odd: being written) */
    __atomic_thread_fence(__ATOMIC_RELEASE);
    for (int i = 0; i < 7; i++) __atomic_store_n(&in->gm_ptr[i], ans[i], __ATOMIC_RELAXED);
    __atomic_store_n(&in->gm_seq, (s | 1u) + 1u, __ATOMIC_RELEASE);   /* (the next even value) */
}
/* game: the last answer into out[7] when it is a new one since *seen (pressed and wheel then the answer's), else the
   same position with no presses and no wheel (taken already). 0: none published yet or being written */
static inline int rp_in_take_gm_pointer(rp_input *in, uint32_t *seen, int32_t out[7]) {
    const uint32_t s0 = __atomic_load_n(&in->gm_seq, __ATOMIC_ACQUIRE);
    if (!s0 || (s0 & 1u)) return 0;
    for (int i = 0; i < 7; i++) out[i] = __atomic_load_n(&in->gm_ptr[i], __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&in->gm_seq, __ATOMIC_RELAXED) != s0) return 0;
    if (out[0] < 0 || out[0] > 2) out[0] = 0;   /* (bounded: hos_mouse_game_pointer's answers) */
    if (out[3] < 0 || out[3] > 65536) out[3] = 0;
    if (out[4] < 0 || out[4] > 65536) out[4] = 0;
    if (s0 == *seen) out[5] = 0, out[6] = 0;
    *seen = s0;
    return 1;
}

/* ---- the policy's inputs, game -> renderer ---- */
static inline void rp_in_publish_policy(rp_input *in, int keyboard_counts, int64_t player_input_ns, float aspect) {
    __atomic_store_n(&in->keyboard_counts, keyboard_counts ? 2 : 1, __ATOMIC_RELAXED);
    __atomic_store_n(&in->player_input_ns, player_input_ns, __ATOMIC_RELAXED);
    if (aspect >= 0.0f) __atomic_store(&in->aspect_ratio, &aspect, __ATOMIC_RELAXED);
}
/* renderer: whether the keyboard counts for `vk` (a mouse button always does, as nn_hid.c's keyboard_counts says) */
static inline int rp_in_keyboard_counts(rp_input *in, int vk) {
    if (vk >= 0x01 && vk <= 0x06 && vk != 0x03) return 1;
    return __atomic_load_n(&in->keyboard_counts, __ATOMIC_RELAXED) != 1;   /* (0: not said yet, On) */
}
static inline float rp_in_aspect_ratio(rp_input *in) {
    float a;
    __atomic_load(&in->aspect_ratio, &a, __ATOMIC_RELAXED);
    return a > 0.2f && a < 5.0f ? a : 0.0f;
}

#endif
