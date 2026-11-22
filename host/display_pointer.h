/* One window-thread sample, consumed by the renderer without querying the window or SDL.
   The dimensions remain available while inactive/minimized; input is discarded on loss of eligibility. */
#pragma once
#include <windows.h>
#include "../gpu/vk/vk_api.h"

typedef struct HosPointer {
    SRWLOCK lock;
    MkwVkPointer point;
    int active;
    MkwVkPointer press;   /* first pending click, in the geometry of its event */
    int64_t wheel;   /* 1/120 notches; a fractional notch survives a read */
} HosPointer;
#define HOS_POINTER_INIT {SRWLOCK_INIT, {0}, 0, {0}, 0}

static inline void hos_pointer_publish(HosPointer *p, MkwVkPointer sample, int active) {
    AcquireSRWLockExclusive(&p->lock);
    active = active && sample.width > 0 && sample.height > 0;
    const uint32_t pressed = p->point.pressed;
    if (active && sample.pressed && !pressed) p->press = sample;
    p->point = sample;
    p->active = active;
    p->point.pressed = active ? pressed | sample.pressed : 0;
    if (!active) p->point.held = 0;
    p->wheel = active ? p->wheel + sample.wheel : 0;
    ReleaseSRWLockExclusive(&p->lock);
}

static inline int hos_pointer_take(HosPointer *p, MkwVkPointer *out) {
    AcquireSRWLockExclusive(&p->lock);
    *out = p->point;
    const int active = p->active;
    if (active && out->pressed) {
        out->x = p->press.x, out->y = p->press.y;
        out->width = p->press.width, out->height = p->press.height;
    }
    out->wheel = active ? (int32_t)(p->wheel / 120) : 0;
    p->wheel %= 120;
    p->point.pressed = 0;
    ReleaseSRWLockExclusive(&p->lock);
    return active;
}

static inline void hos_pointer_size(HosPointer *p, int *w, int *h) {
    AcquireSRWLockShared(&p->lock);
    *w = p->point.width, *h = p->point.height;
    ReleaseSRWLockShared(&p->lock);
}

static inline void hos_pointer_reset(HosPointer *p) {
    AcquireSRWLockExclusive(&p->lock);
    p->active = 0;
    p->point.held = p->point.pressed = 0;
    p->wheel = 0;
    ReleaseSRWLockExclusive(&p->lock);
}

/* (longshot) The script mods' windows on the screen (gpu/vk/vk_api.h MKWVK_UI_RECT_MSG, WM_APP + 13, from the renderer's
   thread): set where the message arrives, read on the window's thread at a click while no menu has the mouse, which is
   then the renderer's, not a capture's or the game's menu's */
typedef struct HosUiRects {
    int64_t r[MKWVK_UI_RECTS];
    int n;
} HosUiRects;

static inline void hos_ui_rects_set(HosUiRects *u, uintptr_t wp, intptr_t lp) {
    const int i = (int)(wp & 0xFF), n = (int)(wp >> 8 & 0xFF);
    if (i < MKWVK_UI_RECTS) __atomic_store_n(&u->r[i], (int64_t)lp, __ATOMIC_RELAXED);
    __atomic_store_n(&u->n, n < MKWVK_UI_RECTS ? n : MKWVK_UI_RECTS, __ATOMIC_RELEASE);
}

/* Whether the point (x, y) of a window w x h (any one unit, the same for both) is on a mod's window */
static inline int hos_ui_rects_hit(const HosUiRects *u, double x, double y, double w, double h) {
    if (!(w > 0) || !(h > 0)) return 0;
    const int n = __atomic_load_n(&u->n, __ATOMIC_ACQUIRE);
    const double fx = x / w * 65535.0, fy = y / h * 65535.0;
    for (int i = 0; i < n; i++) {
        const uint64_t r = (uint64_t)__atomic_load_n(&u->r[i], __ATOMIC_RELAXED);
        const double x0 = (double)(r & 0xFFFF), y0 = (double)(r >> 16 & 0xFFFF), x1 = (double)(r >> 32 & 0xFFFF),
                     y1 = (double)(r >> 48 & 0xFFFF);
        if (fx >= x0 && fx < x1 && fy >= y0 && fy < y1) return 1;
    }
    return 0;
}
