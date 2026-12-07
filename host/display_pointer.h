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
    MkwVkPointer wheel_at;   /* where the pending notch turned, in the geometry of its event */
} HosPointer;
#define HOS_POINTER_INIT {SRWLOCK_INIT, {0}, 0, {0}, 0, {0}}

static inline void hos_pointer_publish(HosPointer *p, MkwVkPointer sample, int active) {
    AcquireSRWLockExclusive(&p->lock);
    active = active && sample.width > 0 && sample.height > 0;
    const uint32_t pressed = p->point.pressed, released = p->point.released;
    if (active && sample.pressed && !pressed) p->press = sample;
    /* (the wheel's point kept as the press's: a move before the read must not carry the notch to another place) */
    if (active && sample.wheel && p->wheel / 120 == 0) p->wheel_at = sample;
    p->point = sample;
    p->active = active;
    p->point.pressed = active ? pressed | sample.pressed : 0;
    p->point.released = active ? released | sample.released : 0;   /* (latched as the presses: a tap between two reads) */
    if (!active) p->point.held = 0;
    p->wheel = active ? p->wheel + sample.wheel : 0;
    ReleaseSRWLockExclusive(&p->lock);
}

static inline int hos_pointer_take(HosPointer *p, MkwVkPointer *out) {
    AcquireSRWLockExclusive(&p->lock);
    *out = p->point;
    const int active = p->active;
    out->wheel = active ? (int32_t)(p->wheel / 120) : 0;
    if (active && out->pressed) {
        out->x = p->press.x, out->y = p->press.y;
        out->width = p->press.width, out->height = p->press.height;
    } else if (active && out->wheel) {   /* (a read with a notch and no press: the point it turned at) */
        out->x = p->wheel_at.x, out->y = p->wheel_at.y;
        out->width = p->wheel_at.width, out->height = p->wheel_at.height;
    }
    p->wheel %= 120;
    p->point.pressed = p->point.released = 0;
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
    p->point.held = p->point.pressed = p->point.released = 0;
    p->wheel = 0;
    ReleaseSRWLockExclusive(&p->lock);
}
