/* host/oot_clock.h alone: hh:mm:ss, the flag word as text, the events (flags changed, a jump, a day), the rate over the last second. */
#include <stdio.h>
#include "oot_clock.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define MS 1000000LL

int main(void) {
    char t[16], f[160];
    oot_clock_hms(36075, t);
    CHECK(!strcmp(t, "10:01:15"));
    oot_clock_hms(0, t);
    CHECK(!strcmp(t, "00:00:00"));
    oot_clock_hms(86399, t);
    CHECK(!strcmp(t, "23:59:59"));
    oot_clock_flag_text(0, f, sizeof f);
    CHECK(!strcmp(f, "0"));
    oot_clock_flag_text(0x200, f, sizeof f);
    CHECK(!strcmp(f, "alt_record(0x200)"));
    oot_clock_flag_text(0x5c, f, sizeof f);          /* 0x4 known, 0x8 0x10 0x40 unknown */
    CHECK(strstr(f, "req_b(0x4)") && strstr(f, "0x8") && strstr(f, "0x10") && strstr(f, "0x40"));
    oot_clock_flag_text(0x20, f, sizeof f);
    CHECK(!strcmp(f, "0x20"));

    static OotClock c;
    memset(&c, 0, sizeof c);
    double pf, ps;
    CHECK(oot_clock_rate(&c, &pf, &ps) == 0);        /* nothing yet */
    /* a clock running at 2 game seconds per frame at 60 Hz (120 per real second), samples each 16.7 ms */
    int64_t frame = 1000, ns = 5000 * MS;
    uint32_t secs = 36000;
    CHECK(oot_clock_feed(&c, frame, ns, secs, 3, 0, 7, 0, 0) == OOT_CLOCK_EV_FIRST);
    for (int i = 0; i < 70; i++) {
        frame++, ns += 16667000LL, secs += 2;
        CHECK(oot_clock_feed(&c, frame, ns, secs, 3, 0, 7, 0, 0) == 0);
    }
    int r = oot_clock_rate(&c, &pf, &ps);
    CHECK(r == 1 && pf > 1.99 && pf < 2.01 && ps > 119 && ps < 121);
    CHECK(c.ev_n == 1 && oot_clock_event(&c, 0)->kind == OOT_CLOCK_EV_FIRST && c.alt == 0);
    /* a stopped clock is a valid zero */
    for (int i = 0; i < 80; i++) frame++, ns += 16667000LL, oot_clock_feed(&c, frame, ns, secs, 3, 0, 7, 0, 0);
    r = oot_clock_rate(&c, &pf, &ps);
    CHECK(r == 1 && pf == 0 && ps == 0);
    /* a set: the request bits come, the clock jumps back to midnight and a day is added, flags 0x5c then 0x4 then 0x20 then 0 */
    frame++, ns += 16667000LL;
    CHECK(oot_clock_feed(&c, frame, ns, secs, 3, 0x6, 7, 21600, 0xffffffffu) == OOT_CLOCK_EV_FLAGS);
    frame++, ns += 16667000LL;
    int k = oot_clock_feed(&c, frame, ns, 0, 4, 0x5c, 7, 21600, 0xffffffffu);
    CHECK(k == (OOT_CLOCK_EV_FLAGS | OOT_CLOCK_EV_JUMP | OOT_CLOCK_EV_DAY));
    CHECK(oot_clock_rate(&c, &pf, &ps) == -1);       /* the jump is inside the window: no rate */
    const OotClockEvent *e = oot_clock_event(&c, c.ev_n - 1);
    CHECK(e->was_flags == 0x6 && e->flags == 0x5c && e->days == 4 && e->secs == 0 && e->frame == frame);
    CHECK(c.ev_total == 3);
    /* 1.3 s later the jump has left the window and the rate is valid again */
    for (int i = 0; i < 80; i++) frame++, ns += 16667000LL, oot_clock_feed(&c, frame, ns, 0, 4, 0x5c, 7, 0, 0);
    CHECK(oot_clock_rate(&c, &pf, &ps) == 1 && ps == 0);
    CHECK(oot_clock_feed(&c, frame + 1, ns + 16667000LL, 0, 4, 0x20, 7, 0, 0) == OOT_CLOCK_EV_FLAGS);
    /* the alternate record is flagged by bit 0x200 */
    oot_clock_feed(&c, frame + 2, ns + 33334000LL, 0, 4, 0x220, 7, 0, 0);
    CHECK(c.alt == 1);
    /* the event ring keeps the newest OOT_CLOCK_EVENTS and counts all */
    for (int i = 0; i < 200; i++) oot_clock_feed(&c, frame + 3 + i, ns + 50000000LL + i * 16667000LL, 0, 4, (uint32_t)(i & 1) ? 0x20 : 0x4, 7, 0, 0);
    CHECK(c.ev_n == OOT_CLOCK_EVENTS && c.ev_total > 200);
    CHECK(oot_clock_event(&c, OOT_CLOCK_EVENTS) == NULL);
    CHECK(oot_clock_event(&c, OOT_CLOCK_EVENTS - 1)->frame == frame + 3 + 199);
    /* a midnight wrap inside one day count is a step back: a jump */
    memset(&c, 0, sizeof c);
    oot_clock_feed(&c, 1, 0, 86399, 0, 0, 0, 0, 0);
    CHECK(oot_clock_feed(&c, 2, MS, 1, 1, 0, 0, 0, 0) == OOT_CLOCK_EV_DAY);   /* day+1 and +2 s: a normal run over midnight, not a jump */
    if (fails) return 1;
    printf("oot_clock_test: ok\n");
    return 0;
}
