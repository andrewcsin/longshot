/* (longshot) The game clock's reading rules: seconds into hh:mm:ss, the time object's flag word T+8 as text, the
   samples kept at each of Link's updates, the clock rate over the last second and the events (a change of the flag word, a jump
   of the clock) the `clock` command lists. No game dependencies, so tests/test_oot_clock.py compiles it alone. host/oot_state_tap.c
   (hos_oot_clock_tick) feeds it from Link's update and holds the lock.

   Where the clock is (the time object T = [WorldMgr + 0x510]; read from the code: the getter main+0x3452280 and the setter
   main+0x34522d0, build addresses 0x83472280 and 0x834722d0, and the game's own set main+0xeee640): the current record is at
   T+0x20, or at T+0x50 while bit 0x200 of the u32 at T+8 is set; seconds since midnight are the u32 at record+8, days the u32 at
   record+0xc. The setter stores the asked seconds and days at T+0x48 / T+0x4c and puts request bits in T+8: bits 0x6 for a mode 1
   set (what the AI node and our `time` make), bit 0x2 set and 0x4 cleared for mode 0. Which bits the time object's own calc sets
   afterwards (0x5c, 0x4, 0x20 were seen in a game during a set) is not known to us: the text for those is the bit's
   value only. */
#ifndef OOT_CLOCK_H
#define OOT_CLOCK_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define OOT_CLOCK_SAMPLES 128      /* about two seconds of Link updates at 60 Hz */
#define OOT_CLOCK_EVENTS 64
#define OOT_CLOCK_JUMP 300         /* more in-game seconds than this between two samples (or any step back) is a jump */
#define OOT_CLOCK_RATE_MIN_NS 200000000LL    /* the rate needs samples at least this far apart ... */
#define OOT_CLOCK_RATE_MAX_NS 1200000000LL   /* ... and looks back at most this far */
#define OOT_CLOCK_ALT_RECORD 0x200u

enum { OOT_CLOCK_EV_FIRST = 1, OOT_CLOCK_EV_FLAGS = 2, OOT_CLOCK_EV_JUMP = 4, OOT_CLOCK_EV_DAY = 8 };

typedef struct { int64_t frame, ns, total; } OotClockSample;   /* total: days * 86400 + seconds */
typedef struct { int64_t frame; uint32_t secs, days, flags, was_flags; int kind; } OotClockEvent;
typedef struct {
    int have;                       /* a clock was read (the world manager and the time object exist) */
    uint32_t secs, days, flags, rec10, req_secs, req_days;
    int alt;                        /* the record read is T+0x50 (bit 0x200 set), else T+0x20 */
    int64_t frame, ns;              /* of the last read */
    OotClockSample ring[OOT_CLOCK_SAMPLES];
    unsigned ring_n, ring_at;       /* samples held, next slot */
    OotClockEvent ev[OOT_CLOCK_EVENTS];
    unsigned ev_n, ev_at;
    uint64_t ev_total;              /* events since the start, so a reader sees a gap */
} OotClock;

static inline void oot_clock_hms(uint32_t secs, char out[16]) {
    snprintf(out, 16, "%02u:%02u:%02u", (secs / 3600) % 100, (secs / 60) % 60, secs % 60);
}

/* The flag word as text: the bits we know the meaning of by name, the others as their value, joined with |; "0" for none */
static inline void oot_clock_flag_text(uint32_t flags, char *out, size_t cap) {
    static const struct { uint32_t bit; const char *name; } known[] = {
        {0x2, "req_mode0_or_busy(0x2)"}, {0x4, "req_b(0x4)"}, {OOT_CLOCK_ALT_RECORD, "alt_record(0x200)"}};
    size_t n = 0;
    uint32_t left = flags;
    out[0] = 0;
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) {
        if (!(flags & known[i].bit)) continue;
        left &= ~known[i].bit;
        n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "%s%s", n ? "|" : "", known[i].name);
    }
    for (uint32_t bit = 1; bit; bit <<= 1)
        if (left & bit) n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "%s0x%x", n ? "|" : "", bit);
    if (!n) snprintf(out, cap, "0");
}

static inline int64_t oot_clock_total(uint32_t secs, uint32_t days) { return (int64_t)days * 86400 + secs; }

/* One read at Link's update. Returns the events it made, OOT_CLOCK_EV_* ORed (0: none), and keeps the last one. */
static inline int oot_clock_feed(OotClock *c, int64_t frame, int64_t ns, uint32_t secs, uint32_t days, uint32_t flags, uint32_t rec10,
                                 uint32_t req_secs, uint32_t req_days) {
    int kind = 0;
    const int64_t total = oot_clock_total(secs, days);
    if (!c->have) kind = OOT_CLOCK_EV_FIRST;
    else {
        const int64_t step = total - oot_clock_total(c->secs, c->days);
        if (flags != c->flags) kind |= OOT_CLOCK_EV_FLAGS;
        if (step < 0 || step > OOT_CLOCK_JUMP) kind |= OOT_CLOCK_EV_JUMP;
        if (days != c->days) kind |= OOT_CLOCK_EV_DAY;
    }
    if (kind) {
        OotClockEvent *e = &c->ev[c->ev_at];
        e->frame = frame, e->secs = secs, e->days = days, e->flags = flags, e->was_flags = c->have ? c->flags : flags, e->kind = kind;
        c->ev_at = (c->ev_at + 1) % OOT_CLOCK_EVENTS;
        if (c->ev_n < OOT_CLOCK_EVENTS) c->ev_n++;
        c->ev_total++;
    }
    c->have = 1;
    c->secs = secs, c->days = days, c->flags = flags, c->rec10 = rec10, c->req_secs = req_secs, c->req_days = req_days;
    c->alt = (flags & OOT_CLOCK_ALT_RECORD) != 0;
    c->frame = frame, c->ns = ns;
    OotClockSample *s = &c->ring[c->ring_at];
    s->frame = frame, s->ns = ns, s->total = total;
    c->ring_at = (c->ring_at + 1) % OOT_CLOCK_SAMPLES;
    if (c->ring_n < OOT_CLOCK_SAMPLES) c->ring_n++;
    return kind;
}

/* Event i counted from the oldest held (0 .. ev_n - 1) */
static inline const OotClockEvent *oot_clock_event(const OotClock *c, unsigned i) {
    if (i >= c->ev_n) return NULL;
    return &c->ev[(c->ev_at + OOT_CLOCK_EVENTS - c->ev_n + i) % OOT_CLOCK_EVENTS];
}

/* The clock's rate from the samples of the last second: in-game seconds per game frame (present) and per real second.
   Returns 1 valid, 0 not enough samples (fewer than OOT_CLOCK_RATE_MIN_NS of them, or no frames between), -1 a jump
   (a step back or more than OOT_CLOCK_JUMP at once) is inside the window, so the number would be wrong. A stopped clock is a valid 0. */
static inline int oot_clock_rate(const OotClock *c, double *per_frame, double *per_sec) {
    *per_frame = *per_sec = 0;
    if (!c->have || c->ring_n < 2) return 0;
    const OotClockSample *newest = &c->ring[(c->ring_at + OOT_CLOCK_SAMPLES - 1) % OOT_CLOCK_SAMPLES], *base = NULL;
    int64_t prev = 0;
    for (unsigned i = 0; i < c->ring_n; i++) {   /* oldest first */
        const OotClockSample *s = &c->ring[(c->ring_at + OOT_CLOCK_SAMPLES - c->ring_n + i) % OOT_CLOCK_SAMPLES];
        if (newest->ns - s->ns > OOT_CLOCK_RATE_MAX_NS || s->ns > newest->ns) continue;
        if (!base) base = s;
        else if (s->total - prev < 0 || s->total - prev > OOT_CLOCK_JUMP) return -1;
        prev = s->total;
    }
    if (!base || newest->ns - base->ns < OOT_CLOCK_RATE_MIN_NS || newest->frame <= base->frame) return 0;
    *per_frame = (double)(newest->total - base->total) / (double)(newest->frame - base->frame);
    *per_sec = (double)(newest->total - base->total) * 1e9 / (double)(newest->ns - base->ns);
    return 1;
}

#endif
