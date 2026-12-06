/* (longshot) Controller health checks: low battery, and SDL's controller update (SDL_UpdateGamepads) repeatedly slow.
   Pure (no SDL, no OS state): host/pad_sdl.c uses it and tests/test_pad_health.py compiles it. A slow update says
   nothing of its cause: a wireless link, a driver, or the polling thread descheduled all look the same here. */
#pragma once

#include <stdint.h>

/* Bitmask carried by HOS_OPT_PAD_HEALTH (gpu/vk/vk_api.h). */
enum {
    PAD_HEALTH_OK = 0,
    PAD_HEALTH_LOW_BATTERY = 1,
    PAD_HEALTH_STALL = 2,
    PAD_HEALTH_BOTH = PAD_HEALTH_LOW_BATTERY | PAD_HEALTH_STALL
};

/* Thresholds for controller health warnings. */
enum { PAD_HEALTH_BATTERY_LOW_PCT = 15 };
#define PAD_HEALTH_POLL_STALL_NS 10000000LL      /* a single SDL_UpdateGamepads call over 10 ms */
#define PAD_HEALTH_STALL_WINDOW_NS 5000000000LL  /* the sliding window repeated stalls are counted in */
enum { PAD_HEALTH_STALL_COUNT = 6 };             /* stalls within the window before flagging */
#define PAD_HEALTH_STALL_CLEAR_NS 15000000000LL  /* no stall for this long: the flag clears */
#define PAD_HEALTH_BATTERY_INTERVAL_NS 30000000000LL

/* 1 when a pad on its battery reports PAD_HEALTH_BATTERY_LOW_PCT or less. percent: hos_sdl_pad_battery's, the percent
   while the pad runs on its battery, -1 on a cable or when it is not known (never low). */
static inline int pad_health_battery_low(int percent) {
    return percent >= 0 && percent <= PAD_HEALTH_BATTERY_LOW_PCT;
}

/* The last PAD_HEALTH_STALL_COUNT stalls' times (a ring), and whether the warning is up. */
typedef struct {
    int64_t at[PAD_HEALTH_STALL_COUNT];
    int n, next;
    int64_t last_stall_ns;
    int stalled;
} PadPollStall;

static inline void pad_health_stall_reset(PadPollStall *s) {
    if (!s) return;
    *s = (PadPollStall){0};
}

/* Record one update's duration (poll_ns) at monotonic time now_ns. Returns 1 while the warning is up: it goes up when
   PAD_HEALTH_STALL_COUNT stalls (each over 10 ms) fall within any 5 s, and comes down once no stall has been seen for
   PAD_HEALTH_STALL_CLEAR_NS, so a later run of stalls raises it again. */
static inline int pad_health_record_poll(PadPollStall *s, int64_t now_ns, int64_t poll_ns) {
    if (!s) return 0;
    if (poll_ns > PAD_HEALTH_POLL_STALL_NS) {
        s->at[s->next] = now_ns;
        s->next = (s->next + 1) % PAD_HEALTH_STALL_COUNT;
        if (s->n < PAD_HEALTH_STALL_COUNT) s->n++;
        s->last_stall_ns = now_ns;
        /* (the ring full, its oldest is next: all of them within the window) */
        if (s->n == PAD_HEALTH_STALL_COUNT && now_ns - s->at[s->next] <= PAD_HEALTH_STALL_WINDOW_NS) s->stalled = 1;
    } else if (s->stalled && now_ns - s->last_stall_ns > PAD_HEALTH_STALL_CLEAR_NS) {
        pad_health_stall_reset(s);
    }
    return s->stalled;
}
