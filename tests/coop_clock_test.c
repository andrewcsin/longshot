/* Co-op's shared day and night, the game-free part (host/coop_clock.c as it is, with a stand-in for the game's clock).
   Directed cases for every rule in host/coop_clock.h, then two and three games run against each other over a delayed link with
   pauses, loads, songs and changes of map. tests/test_coop_clock.py compiles this with the code under test, and again with each
   deliberately broken copy of it (--mutation): every one must fail here.

   The stand-in clock: game seconds since day 0, midnight, that run at 120 a real second; the day word is the day mod 8. A "set" is
   what the game's setter does: the time of day becomes the one asked for and a day is counted when it is earlier than now. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_clock.h"

static int failures;
static const char *current_case = "";
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %s:%d (%s): %s\n", __FILE__, __LINE__, current_case, #x); failures++; } } while (0)
#define NEAR(a, b, tol) do { const int64_t a_ = (int64_t)(a), b_ = (int64_t)(b); if (a_ < b_ - (int64_t)(tol) || a_ > b_ + (int64_t)(tol)) { \
        fprintf(stderr, "FAIL: %s:%d (%s): %s is %" PRId64 ", wanted %" PRId64 " +-%d\n", __FILE__, __LINE__, current_case, #a, a_, b_, (int)(tol)); failures++; } } while (0)

enum { HOUR = 3600, DAY = 86400 };
#define MEMBERS 3

/* ---- one game: the engine, its stand-in clock, and the members it hears */
typedef struct {
    int id, runs, event, send;     /* member id, its clock runs, it is in an event, it sends */
    uint64_t session, abs, acc, total;   /* abs: its clock; total: what it says */
    uint32_t seq, flags;
    char area[48];
    uint64_t next_ms;
} Peer;

typedef struct {
    CoopClock c;
    uint64_t now, abs, acc;
    int playing, event, runs, takes;   /* takes: a set is applied; runs: the clock moves */
    char area[48];
    uint32_t accepted;
    Peer peer[MEMBERS + 1];
    int sets_asked, last_member;
    CoopClockSet last_set;
    uint64_t abs_set_to, apply_at, apply_to;
    unsigned delay_ms;   /* the game shows a set this long after it was asked */
    int applying;
} Rig;

static uint32_t sec_of(uint64_t abs) { return (uint32_t)(abs % DAY); }
static uint32_t day_of(uint64_t abs) { return (uint32_t)(abs / DAY % COOP_CLOCK_DAYS); }

static void rig_look(Rig *r) {
    CoopClockLook l = {.now_ms = r->now, .valid = 1, .playing = r->playing, .event = r->event, .sec = sec_of(r->abs), .day = day_of(r->abs), .area = r->area};
    coop_clock_look(&r->c, &l);
}

static void rig_init(Rig *r, uint64_t abs) {
    memset(r, 0, sizeof *r);
    coop_clock_init(&r->c);
    coop_clock_set_enabled(&r->c, 1);
    r->c.joined = 1;   /* the directed cases below test the furthest-ahead rule, which is what applies after the join; the join has its own cases (joining) */
    r->now = 1000000, r->abs = abs, r->playing = r->runs = r->takes = 1;
    snprintf(r->area, sizeof r->area, "Field");
    r->accepted = 0xfe;
    for (int i = 1; i <= MEMBERS; i++) r->peer[i] = (Peer){.id = i + 1, .session = 100u + (unsigned)i, .runs = 1, .flags = COOP_CLOCK_RUNNING};
    for (int i = 1; i <= MEMBERS; i++) snprintf(r->peer[i].area, sizeof r->peer[i].area, "Field");
}

static void apply_set(Rig *r, const CoopClockSet *s) {   /* the game's setter */
    uint64_t to = r->abs / DAY * DAY + s->sec;
    if (s->sec < sec_of(r->abs)) to += DAY;
    r->abs_set_to = to;
    if (!r->takes) return;
    if (r->delay_ms) r->applying = 1, r->apply_at = r->now + r->delay_ms, r->apply_to = to;
    else r->abs = to;
}

/* the member's message as it would be now */
static size_t peer_bytes(Peer *p, uint8_t *out, size_t cap) {
    CoopClockMsg m = {.flags = (uint8_t)p->flags, .seq = ++p->seq, .total = p->total, .sec = sec_of(p->abs), .day = (uint8_t)day_of(p->abs)};
    snprintf(m.area, sizeof m.area, "%s", p->area);
    return coop_clock_pack(out, cap, &m);
}
static int feed(Rig *r, Peer *p) {
    uint8_t b[COOP_MAX_MESSAGE];
    const size_t n = peer_bytes(p, b, sizeof b);
    return coop_clock_receive(&r->c, p->id, p->session, r->now, b, n);
}

/* one frame of ms: the clocks move, the game looks, the members that send do */
static void rig_frame(Rig *r, unsigned ms) {
    r->now += ms;
    if (r->runs && r->playing) r->acc += (uint64_t)ms * COOP_CLOCK_RATE, r->abs += r->acc / 1000, r->acc %= 1000;
    if (r->applying && r->now >= r->apply_at) r->abs = r->apply_to, r->applying = 0;
    for (int i = 1; i <= MEMBERS; i++) {
        Peer *p = &r->peer[i];
        if (p->runs) p->acc += (uint64_t)ms * COOP_CLOCK_RATE, p->abs += p->acc / 1000, p->total += p->acc / 1000, p->acc %= 1000;
        if (p->send && r->now >= p->next_ms) feed(r, p), p->next_ms = r->now + COOP_CLOCK_SEND_MS;
    }
    rig_look(r);
}
static void rig_run(Rig *r, unsigned ms) {
    for (unsigned done = 0; done < ms;) {
        const unsigned step = ms - done < 17 ? ms - done : (done / 17 % 3 ? 17 : 16);
        rig_frame(r, step ? step : 1);
        done += step ? step : 1;
    }
}
static int rig_poll(Rig *r) {
    CoopClockSet s;
    if (!coop_clock_poll(&r->c, r->now, r->accepted, &s)) return 0;
    r->last_set = s, r->last_member = s.member, r->sets_asked++;
    apply_set(r, &s);
    coop_clock_issued(&r->c, r->now, &s);
    return 1;
}
/* run ms in frames, polling every frame as the game does; how many sets were asked */
static int rig_play(Rig *r, unsigned ms) {
    int sets = 0;
    for (unsigned done = 0; done < ms; done += 17) {
        rig_frame(r, 17);
        sets += rig_poll(r);
    }
    return sets;
}
static size_t rig_out(Rig *r, CoopClockMsg *m) {
    uint8_t b[COOP_MAX_MESSAGE];
    const size_t n = coop_clock_outgoing(&r->c, r->now, b, sizeof b);
    if (n) CHECK(coop_clock_parse(b, n, m));
    return n;
}

/* Member i+1 sends its total as the game's own plus `lead`, as a running clock does for `seconds` of this game's time */
static void lead_by(Rig *r, int i, int64_t lead, unsigned seconds) {
    Peer *p = &r->peer[i];
    p->total = (uint64_t)((int64_t)r->c.total + lead);
    p->abs = r->abs + 6 * HOUR;   /* a time of day of its own */
    p->runs = p->send = 1;
    p->flags = COOP_CLOCK_RUNNING;
    p->next_ms = r->now;
    rig_run(r, seconds * 1000);
}

/* a game that has been running for a while: quiet over, the clock seen to run */
static void settled(Rig *r, uint64_t abs) {
    rig_init(r, abs);
    rig_run(r, COOP_CLOCK_QUIET_LOAD_MS + COOP_CLOCK_RUNNING_MS + 1000);
    r->c.total = 200000;   /* a run of some length: totals below it are possible */
}

/* ---- the wire */
static void wire(void) {
    current_case = "wire";
    CoopClockMsg m = {.flags = COOP_CLOCK_RUNNING | COOP_CLOCK_EVENT, .seq = 0xdeadbeef, .total = 0x0123456789abcdefULL, .sec = 86399, .day = 7}, back;
    snprintf(m.area, sizeof m.area, "HyruleField_Adult");
    uint8_t b[COOP_MAX_MESSAGE];
    const size_t n = coop_clock_pack(b, sizeof b, &m);
    CHECK(n == COOP_CLOCK_HEAD + strlen(m.area));
    CHECK(b[0] == COOP_CLOCK_VERSION && b[1] == 3 && b[2] == 0xef && b[5] == 0xde && b[6] == 0xef && b[13] == 0x01 && b[14] == 0x7f && b[15] == 0x51 && b[18] == 7 && b[19] == strlen(m.area));
    CHECK(coop_clock_parse(b, n, &back) && back.flags == m.flags && back.seq == m.seq && back.total == m.total && back.sec == m.sec && back.day == m.day && !strcmp(back.area, m.area));
    CHECK(!coop_clock_pack(b, n - 1, &m));                 /* no room */
    CHECK(!coop_clock_parse(b, n - 1, &back) && !coop_clock_parse(b, n + 1, &back) && !coop_clock_parse(b, 0, &back));
    uint8_t bad[COOP_MAX_MESSAGE];
    memcpy(bad, b, n), bad[0] = 2;
    CHECK(!coop_clock_parse(bad, n, &back));               /* another version */
    memcpy(bad, b, n), bad[1] = 4;
    CHECK(!coop_clock_parse(bad, n, &back));               /* a flag it does not know */
    memcpy(bad, b, n), bad[1] = 0x80 | 1;
    CHECK(!coop_clock_parse(bad, n, &back));
    memcpy(bad, b, n), bad[19] = 0;
    CHECK(!coop_clock_parse(bad, COOP_CLOCK_HEAD, &back)); /* no map */
    memcpy(bad, b, n), bad[19] = (uint8_t)(COOP_POS_TEXT + 1);
    CHECK(!coop_clock_parse(bad, COOP_CLOCK_HEAD + COOP_POS_TEXT + 1, &back));   /* a map name that does not fit */
    memcpy(bad, b, n), bad[COOP_CLOCK_HEAD + 2] = 0x01;
    CHECK(!coop_clock_parse(bad, n, &back));               /* not printable */
    memcpy(bad, b, n), bad[COOP_CLOCK_HEAD + 2] = 0x7f;
    CHECK(!coop_clock_parse(bad, n, &back));
    memcpy(bad, b, n), bad[14] = 0x80, bad[15] = 0x51, bad[16] = 0x01, bad[17] = 0;   /* 86400 */
    CHECK(!coop_clock_parse(bad, n, &back));
    memcpy(bad, b, n), bad[18] = 8;
    CHECK(!coop_clock_parse(bad, n, &back));               /* a day that is not one */
    CoopClockMsg odd = m;
    odd.flags = 4;
    CHECK(!coop_clock_pack(b, sizeof b, &odd));
    odd = m, odd.sec = DAY;
    CHECK(!coop_clock_pack(b, sizeof b, &odd));
    odd = m, odd.day = 8;
    CHECK(!coop_clock_pack(b, sizeof b, &odd));
    odd = m, odd.area[0] = 0;
    CHECK(!coop_clock_pack(b, sizeof b, &odd));
    odd = m, memset(odd.area, 'A', sizeof odd.area);                    /* no end to the name within the buffer */
    CHECK(!coop_clock_pack(b, sizeof b, &odd));
    odd = m, odd.area[3] = '\n';
    CHECK(!coop_clock_pack(b, sizeof b, &odd));
    odd = m, memset(odd.area, 'B', COOP_POS_TEXT), odd.area[COOP_POS_TEXT] = 0;
    CHECK(coop_clock_pack(b, sizeof b, &odd) == COOP_CLOCK_HEAD + COOP_POS_TEXT && coop_clock_parse(b, COOP_CLOCK_HEAD + COOP_POS_TEXT, &back));
    CHECK(COOP_CLOCK_HEAD + COOP_POS_TEXT <= COOP_MAX_MESSAGE);
}

/* ---- the rule: absent is off */
static void rule(void) {
    current_case = "rule";
    CoopRules r;
    memset(&r, 0, sizeof r);
    CHECK(!coop_clock_rule_on(&r));                                         /* omitted */
    CHECK(!coop_clock_rule_on(NULL));
    coop_rules_default(&r);
    CHECK(!coop_clock_rule_on(&r));                                         /* the registry's defaults never turn it on */
    memset(&r, 0, sizeof r);
    CHECK(coop_feature_set(&r, COOP_CLOCK_RULE, 0) && !coop_clock_rule_on(&r));
    CHECK(coop_feature_set(&r, COOP_CLOCK_RULE, 1) && coop_clock_rule_on(&r));
    if (coop_feature_set(&r, COOP_CLOCK_RULE, 2)) CHECK(!coop_clock_rule_on(&r));   /* only 1 is on */
    if (coop_feature_set(&r, COOP_CLOCK_RULE, -1)) CHECK(!coop_clock_rule_on(&r));
    /* a charter that carries the rule outside the registry's range (forged, or from a later version: the registry itself refuses to write it) is off,
       whatever the value: a reader that looked at the value alone would call 2 "on" */
    memset(&r, 0, sizeof r);
    r.features.count = 1, r.features.bytes[0] = COOP_CLOCK_RULE, r.features.bytes[1] = 2, r.features.bytes[2] = 0;
    CHECK(!coop_clock_rule_on(&r));
    memset(&r, 0, sizeof r);
    CHECK(coop_feature_set(&r, 56, 1) && coop_feature_set(&r, 58, 45) && !coop_clock_rule_on(&r));   /* its neighbours are not it (58 is the bleed-out seconds: 10 to 240) */
    CHECK(COOP_CLOCK_KIND == 13 && COOP_CLOCK_RULE == 57);
}

/* ---- this game's own clock: the total */
static void forward(void) {
    current_case = "forward";
    CHECK(coop_clock_forward(0, 0, 0, 0) == 0);
    CHECK(coop_clock_forward(100, 3, 220, 3) == 120);
    CHECK(coop_clock_forward(DAY - 60, 7, 60, 0) == 120);               /* 7 to 0 is a day on */
    CHECK(coop_clock_forward(14 * HOUR + 1680, 7, 13 * HOUR, 0) == DAY - 5280);   /* a set to an earlier hour that counted a day */
    CHECK(coop_clock_forward(13 * HOUR, 2, 14 * HOUR, 2) == HOUR);
    CHECK(coop_clock_forward(14 * HOUR, 2, 13 * HOUR, 2) == 8 * DAY - HOUR);   /* an earlier reading with no day counted is a lap of the week */
    CHECK(coop_clock_forward(0, 0, 0, 7) == 7 * DAY);
}

static void total(void) {
    current_case = "total";
    Rig r;
    rig_init(&r, 2 * DAY + 10 * HOUR);
    const uint64_t base = r.abs;
    rig_run(&r, 10000);
    NEAR(r.c.total, r.abs - base, 4);                                  /* the first reading is the baseline, every step adds */
    NEAR(r.c.total, 1200, 6);
    /* across midnight, the day word 7 -> 0 */
    rig_init(&r, 7 * DAY + DAY - 100);
    rig_run(&r, 3000);
    CHECK(day_of(r.abs) == 0 && r.c.total >= 340 && r.c.total <= 362);
    /* a song: 12 hours at once; it raises the total by what it moved, and it is a jump */
    rig_init(&r, 3 * DAY + 20 * HOUR);
    rig_run(&r, 1000);
    const uint64_t before = r.c.total;
    r.abs += 12 * HOUR;
    rig_run(&r, 17);
    NEAR(r.c.total - before, 12 * HOUR, 8);
    CHECK(r.c.st.jumps == 1 && r.c.jumped);
    /* the set of an earlier hour that the game counts a day for: what running across midnight would have counted */
    rig_init(&r, 3 * DAY + 14 * HOUR);
    rig_run(&r, 1000);
    const uint64_t b2 = r.c.total, abs_before = r.abs;
    r.abs = 4 * DAY + 13 * HOUR;   /* 14:00 -> 13:00, a day on */
    rig_run(&r, 17);
    NEAR(r.c.total - b2, (4 * DAY + 13 * HOUR) - abs_before, 8);
    /* a step of more than 36 hours is no clock: counted, never added */
    rig_init(&r, 2 * DAY);
    rig_run(&r, 1000);
    const uint64_t b3 = r.c.total;
    r.abs += 40 * HOUR;
    rig_run(&r, 17);
    CHECK(r.c.total - b3 < 20 && r.c.st.local_refused == 1 && r.c.st.jumps == 0);
    rig_run(&r, 1000);
    NEAR(r.c.total - b3, 120, 24);                                     /* and it goes on from there */
    /* a reading that went back (a load that was not announced) is a lap of the week: refused */
    rig_init(&r, 5 * DAY + 10 * HOUR);
    rig_run(&r, 1000);
    const uint64_t b4 = r.c.total;
    r.abs -= 2 * HOUR;
    rig_run(&r, 17);
    CHECK(r.c.total - b4 < 20 && r.c.st.local_refused == 1);
    /* a load or a change of map is a break, not a step; a pause is the same */
    rig_init(&r, 5 * DAY + 10 * HOUR);
    rig_run(&r, 2000);
    const uint64_t b5 = r.c.total;
    r.playing = 0;
    rig_run(&r, 500);
    r.abs += 5 * HOUR;                                                  /* the saved time */
    rig_run(&r, 500);
    r.playing = 1;
    rig_run(&r, 1000);
    CHECK(r.c.total - b5 < 130 && !r.c.st.local_refused && !r.c.st.jumps);
    /* a standing clock adds nothing */
    rig_init(&r, 0);
    rig_run(&r, 1000);
    const uint64_t b6 = r.c.total;
    r.runs = 0;
    rig_run(&r, 5000);
    CHECK(r.c.total == b6);
    (void)b6;
    /* an unreadable clock is a break too */
    rig_init(&r, 0);
    rig_run(&r, 1000);
    CoopClockLook l = {.now_ms = r.now + 17, .valid = 0, .playing = 1, .area = "Field"};
    coop_clock_look(&r.c, &l);
    CHECK(!r.c.have && !r.c.running_since);
    CoopClockLook bad = {.now_ms = r.now + 34, .valid = 1, .playing = 1, .sec = DAY, .day = 0, .area = "Field"};
    coop_clock_look(&r.c, &bad);
    CHECK(!r.c.have);
    bad.sec = 0, bad.day = 8, bad.now_ms += 17;
    coop_clock_look(&r.c, &bad);
    CHECK(!r.c.have);
}

/* ---- running */
static void running(void) {
    current_case = "running";
    Rig r;
    rig_init(&r, DAY);
    rig_run(&r, 1500);
    CHECK(!coop_clock_running(&r.c, r.now));                           /* not yet two seconds */
    rig_run(&r, 400);
    CHECK(!coop_clock_running(&r.c, r.now));
    rig_run(&r, 200);
    CHECK(coop_clock_running(&r.c, r.now));
    CHECK(!coop_clock_running(&r.c, r.now + 5000));                   /* and with no look at all for seconds it is not seen to run */
    r.runs = 0;
    rig_run(&r, 800);
    CHECK(coop_clock_running(&r.c, r.now));                            /* a stand of under a second is a stand of one frame's size */
    rig_run(&r, 400);
    CHECK(!coop_clock_running(&r.c, r.now));                           /* it stands */
    r.runs = 1;
    rig_run(&r, 1900);
    CHECK(!coop_clock_running(&r.c, r.now));                           /* two seconds again from the first step */
    rig_run(&r, 300);
    CHECK(coop_clock_running(&r.c, r.now));
    /* a clock that never moves never runs, and says so */
    Rig s;
    rig_init(&s, DAY);
    s.runs = 0;
    rig_run(&s, 30000);
    CHECK(!coop_clock_running(&s.c, s.now));
    CoopClockMsg m;
    CHECK(rig_out(&s, &m) && !(m.flags & COOP_CLOCK_RUNNING));
    /* the flags it sends */
    rig_init(&s, DAY);
    rig_run(&s, 6000);
    rig_out(&s, &m);
    CHECK((m.flags & COOP_CLOCK_RUNNING) && !(m.flags & COOP_CLOCK_EVENT));
    s.event = 1;
    rig_run(&s, 300);
    CHECK(rig_out(&s, &m) && (m.flags & COOP_CLOCK_EVENT) && (m.flags & COOP_CLOCK_RUNNING));
}

/* ---- sending */
static void sending(void) {
    current_case = "sending";
    Rig r;
    rig_init(&r, 3 * DAY + 5 * HOUR);
    CoopClockMsg m;
    rig_run(&r, 4000);
    CHECK(!rig_out(&r, &m));                                           /* the quiet time after the start */
    rig_run(&r, 1100);
    CHECK(rig_out(&r, &m));                                            /* then at once */
    CHECK(m.seq == 1 && m.sec == sec_of(r.abs) && m.day == day_of(r.abs) && m.total == r.c.total && !strcmp(m.area, "Field"));
    rig_run(&r, 150);
    CHECK(!rig_out(&r, &m));
    rig_run(&r, 800);
    CHECK(!rig_out(&r, &m));                                           /* one a second */
    rig_run(&r, 100);
    CHECK(rig_out(&r, &m) && m.seq == 2);
    /* at once after a big step, but not within 200 ms of the last */
    rig_run(&r, 100);
    r.abs += 3 * HOUR;
    rig_run(&r, 17);
    CHECK(!rig_out(&r, &m));
    rig_run(&r, 100);
    CHECK(rig_out(&r, &m) && m.seq == 3 && m.total == r.c.total);
    rig_run(&r, 300);
    CHECK(!rig_out(&r, &m));                                           /* the jump went out once */
    /* at once after a change of the flags and of the map */
    r.event = 1;
    rig_run(&r, 17);
    CHECK(rig_out(&r, &m) && (m.flags & COOP_CLOCK_EVENT) && m.seq == 4);
    rig_run(&r, 300);
    snprintf(r.area, sizeof r.area, "Forest");
    rig_run(&r, 17);
    CHECK(rig_out(&r, &m) && !strcmp(m.area, "Forest") && m.seq == 5);
    /* no map, no message; a map that is not text, no message */
    rig_run(&r, 1100);
    r.area[0] = 0;
    rig_run(&r, 17);
    CHECK(!rig_out(&r, &m));
    snprintf(r.area, sizeof r.area, "Fo\x01rest");
    rig_run(&r, 17);
    CHECK(!rig_out(&r, &m));
    {   /* a name longer than the 47 bytes POS carries is no map */
        char big[64];
        memset(big, 'M', sizeof big - 1), big[sizeof big - 1] = 0;
        CoopClockLook l = {.now_ms = r.now + 17, .valid = 1, .playing = 1, .sec = sec_of(r.abs), .day = day_of(r.abs), .area = big};
        r.now += 17;
        coop_clock_look(&r.c, &l);
        CHECK(!r.c.area[0] && !rig_out(&r, &m));
    }
    snprintf(r.area, sizeof r.area, "Field");
    /* not while a set is under way, not in the quiet time of a set or a load */
    rig_run(&r, 1100);
    CHECK(rig_out(&r, &m));
    r.playing = 0;
    rig_run(&r, 100);
    CHECK(!rig_out(&r, &m));
    r.playing = 1;
    rig_run(&r, 4500);
    CHECK(!rig_out(&r, &m));                                           /* nothing for five seconds after the break */
    rig_run(&r, 1000);
    CHECK(rig_out(&r, &m));
    /* the buffer is too small: nothing, and the counter stays */
    rig_run(&r, 1100);
    uint8_t tiny[8];
    const uint32_t seq = r.c.seq;
    CHECK(!coop_clock_outgoing(&r.c, r.now, tiny, sizeof tiny) && r.c.seq == seq);
    /* off: nothing */
    coop_clock_set_enabled(&r.c, 0);
    rig_run(&r, 100);
    CHECK(!rig_out(&r, &m));
    /* the counter goes on after the layer was off, so a receiver does not take a message again */
    coop_clock_set_enabled(&r.c, 1);
    rig_run(&r, COOP_CLOCK_QUIET_LOAD_MS + 1000);
    CHECK(rig_out(&r, &m) && m.seq == seq + 1);
    CHECK(r.c.total < 1300);                                           /* and it starts from 0 */
}

/* ---- deciding */
static void deciding(void) {
    current_case = "deciding";
    Rig r;
    CoopClockSet s;
    /* a lead of five real seconds or more sets the clock to the member's time of day, carried on by the age of its message */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 2);
    r.peer[1].send = 0;
    r.peer[1].runs = 0;   /* it falls silent after its last message, so the carry is the age */
    uint64_t age_ms = r.now - r.c.peer[2].recv_ms;
    const uint32_t its_sec = r.c.peer[2].sec;
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    CHECK(s.member == 2 && s.session == 101 && s.sec == (its_sec + age_ms * COOP_CLOCK_RATE / 1000) % DAY);
    NEAR(s.total, r.c.peer[2].total + age_ms * COOP_CLOCK_RATE / 1000, 0);
    CHECK(s.from_sec == sec_of(r.abs) && s.from_day == day_of(r.abs));
    CHECK(s.forward == (s.sec + DAY - s.from_sec) % DAY && s.forward > COOP_CLOCK_THRESHOLD_S);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));               /* asking again changes nothing until the caller says what it did */

    /* less than five real seconds is the same sky */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 400, 3);
    CHECK(rig_play(&r, 2000) == 0 && !r.c.st.aligned);
    CHECK(r.sets_asked == 0);
    /* more is not */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 800, 3);
    r.peer[1].abs = r.abs + 6 * HOUR;
    CHECK(rig_play(&r, 1500) == 1 && r.sets_asked == 1 && r.last_member == 2);

    /* a lower total never moves a game, however late in the day it says it is */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, -5000, 4);
    r.peer[1].abs = r.abs + 11 * HOUR;
    CHECK(rig_play(&r, 8000) == 0 && !r.c.st.aligned);
    lead_by(&r, 1, 0, 3);
    CHECK(rig_play(&r, 8000) == 0);                                    /* nor an equal one */
    /* a game that is ahead is never touched: the member that lags follows, this one stays */
    CoopClockMsg m;
    rig_out(&r, &m);
    CHECK(r.sets_asked == 0 && !r.c.pending);

    /* the highest total wins, the lower id among equals */
    settled(&r, 2 * DAY + 8 * HOUR);
    for (int i = 1; i <= 3; i++) r.peer[i].total = r.c.total + (i == 1 ? 1500 : i == 2 ? 4000 : 2500), r.peer[i].abs = r.abs + (uint64_t)i * 3 * HOUR, r.peer[i].send = 1, r.peer[i].next_ms = r.now;
    rig_run(&r, 2200);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s) && s.member == 3);
    settled(&r, 2 * DAY + 8 * HOUR);
    for (int i = 1; i <= 2; i++) r.peer[i].total = r.c.total + 3000, r.peer[i].abs = r.abs + (uint64_t)i * 3 * HOUR, r.peer[i].send = 1, r.peer[i].next_ms = r.now;
    rig_run(&r, 2200);
    r.peer[1].total = r.peer[2].total;
    rig_run(&r, 1001);
    r.peer[1].total = r.peer[2].total = r.peer[2].total;
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s) && (s.member == 2 || s.member == 3));
    {
        /* the same total heard at the same moment: the lower id */
        settled(&r, 2 * DAY + 8 * HOUR);
        Peer *a = &r.peer[1], *b = &r.peer[2];
        a->total = b->total = r.c.total + 3000;
        a->abs = b->abs = r.abs + 3 * HOUR;
        a->runs = b->runs = 0;
        feed(&r, b), feed(&r, a);
        rig_run(&r, 1000);
        a->total = b->total = a->total + 120;
        feed(&r, b), feed(&r, a);
        a->send = b->send = 0;
        CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s) && s.member == a->id);
    }

    /* only a member this player accepted */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 4000, 3);
    r.accepted &= ~(1u << 2);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    CHECK(!r.c.peer[2].any);                                           /* and what was kept of it is gone */
    r.accepted |= 1u << 2;
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));              /* accepted again: nothing to follow until it speaks */
    lead_by(&r, 1, 4000, 3);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));

    /* only in the same map */
    settled(&r, 2 * DAY + 8 * HOUR);
    snprintf(r.peer[1].area, sizeof r.peer[1].area, "Forest");
    lead_by(&r, 1, 4000, 4);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    snprintf(r.peer[1].area, sizeof r.peer[1].area, "Field");
    rig_run(&r, 2100);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    snprintf(r.peer[1].area, sizeof r.peer[1].area, "field");           /* the same name, spelled differently, is another map */
    rig_run(&r, 1100);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    snprintf(r.peer[1].area, sizeof r.peer[1].area, "Field");
    rig_run(&r, 1100);
    r.area[0] = 0;                                                     /* this game's map unknown */
    rig_run(&r, 17);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));

    /* only a member heard within three seconds */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 4000, 3);
    r.peer[1].send = 0, r.peer[1].runs = 0;
    rig_run(&r, 2900 - (unsigned)(r.now - r.c.peer[2].recv_ms));      /* heard 2.9 s ago */
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    rig_run(&r, 200);                                                  /* 3.1 s ago */
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));

    /* only a member whose clock runs: its flag, and its total going up */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 4000, 3);
    r.peer[1].flags = 0;
    rig_run(&r, 1100);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    r.peer[1].flags = COOP_CLOCK_RUNNING;
    rig_run(&r, 1100);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    r.peer[1].runs = 0;                                                /* says running, but its total stands */
    rig_run(&r, 2200);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));

    /* in no event: its flag */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 4000, 3);
    r.peer[1].flags = COOP_CLOCK_RUNNING | COOP_CLOCK_EVENT;
    rig_run(&r, 1100);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    r.peer[1].flags = COOP_CLOCK_RUNNING;
    rig_run(&r, 1100);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));

    /* no event here: it waits, it does not refuse */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 4000, 3);
    r.event = 1;
    rig_run(&r, 17);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    rig_run(&r, 2000);
    r.peer[1].runs = r.peer[1].send = 1;
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    r.event = 0;
    rig_run(&r, 17);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    CHECK(!r.c.st.denied && !r.c.st.failed && !r.c.st.refused);

    /* a clock that stands never leads and is never set: it cannot be seen to advance */
    settled(&r, 2 * DAY + 8 * HOUR);
    r.runs = 0;
    lead_by(&r, 1, 4000, 4);
    CHECK(!coop_clock_running(&r.c, r.now));
    CHECK(rig_play(&r, 3000) == 0);
    CHECK(!rig_out(&r, &m) || !(m.flags & COOP_CLOCK_RUNNING));
    CHECK(coop_clock_leader(&r.c, r.now, r.accepted, NULL) == 2);   /* the member counts; this game's own clock is what stands */
    /* and a peer that is not accepted or stands is no leader to anyone */
    uint64_t ahead = 0;
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 4000, 3);
    CHECK(coop_clock_leader(&r.c, r.now, r.accepted, &ahead) == 2 && ahead > 3000);
    CHECK(coop_clock_leader(&r.c, r.now, 0, &ahead) == 0 && ahead == 0);

    /* the layer is off: nothing is decided and nothing is taken */
    settled(&r, 2 * DAY + 8 * HOUR);
    lead_by(&r, 1, 4000, 3);
    coop_clock_set_enabled(&r.c, 0);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    CHECK(feed(&r, &r.peer[1]) == COOP_CLOCK_OFF);
}

/* ---- a set: adopted, seen to take, rate limited, not retried */
static void sets(void) {
    current_case = "sets";
    Rig r;
    CoopClockSet s;
    /* adopted, not added: the total after a set is the member's, not this game's plus the distance moved */
    settled(&r, 1 * DAY + 8 * HOUR);
    r.c.total = 1000;
    lead_by(&r, 1, 19000, 3);
    r.peer[1].send = 0;
    r.peer[1].runs = 0;
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    const uint64_t asked = s.total, fwd = s.forward;
    CHECK(fwd > 3000);
    CHECK(rig_poll(&r) == 1 && r.c.pending);
    rig_run(&r, 17);
    CHECK(!r.c.pending && r.c.st.sets == 1);
    NEAR(r.c.total, asked, 40);                                         /* adopted (carried on by the frames since) */
    CHECK(r.c.total > asked - 100 && r.c.total != 1000 + fwd);       /* not 1000 + the distance */
    NEAR(sec_of(r.abs), r.last_set.sec + 0, 60);
    /* a set that took asks for nothing more: the totals agree now */
    CHECK(rig_play(&r, 8000) == 0 && r.c.st.sets == 1);
    /* a game that shows the set a second after it was asked: the total is the member's carried on to when it showed */
    settled(&r, 1 * DAY + 8 * HOUR);
    r.delay_ms = 1000;
    lead_by(&r, 1, 19000, 3);
    r.peer[1].send = 0;
    r.peer[1].runs = 0;
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    const uint64_t asked_late = s.total;
    CHECK(rig_poll(&r) == 1);
    rig_run(&r, 900);
    CHECK(r.c.pending && !r.c.st.sets);                                /* not yet: nothing has moved */
    for (int i = 0; i < 100 && r.c.pending; i++) rig_run(&r, 17);
    CHECK(!r.c.pending && r.c.st.sets == 1 && !r.c.st.failed);
    NEAR(r.c.total, asked_late + 1000 * COOP_CLOCK_RATE / 1000, 8);   /* at the frame it showed */

    /* after a set: no new set for five seconds, even when the member is far ahead again */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 3);
    CHECK(rig_poll(&r) == 1);
    rig_run(&r, 100);
    r.peer[1].total += 50000;
    r.peer[1].abs += 6 * HOUR;
    r.peer[1].next_ms = r.now;
    uint64_t at = r.now;
    int again = 0;
    while (r.now - at < 4700 && !again) rig_run(&r, 17), again = rig_poll(&r);
    CHECK(!again);                                                     /* five seconds since the first set not yet over */
    rig_run(&r, 300);
    again = 0;
    for (int i = 0; i < 400 && !again; i++) rig_run(&r, 17), again = rig_poll(&r);
    CHECK(again && r.now - at >= 4900);

    /* a set that did not take: counted, not tried again, until the next load */
    settled(&r, 1 * DAY + 8 * HOUR);
    r.takes = 0;
    lead_by(&r, 1, 5000, 3);
    CHECK(rig_poll(&r) == 1 && r.c.pending);
    rig_run(&r, 2900);
    CHECK(r.c.pending && !r.c.st.failed);
    rig_run(&r, 300);
    CHECK(!r.c.pending && r.c.st.failed == 1 && r.c.stopped && !r.c.st.sets);
    CHECK(r.c.total < 1000000 && r.c.total < r.peer[1].total);          /* the total was not adopted */
    CHECK(rig_play(&r, 30000) == 0);                                   /* and the member is still ahead */
    CHECK(r.sets_asked == 1);
    /* the next load clears it: a new save may run its clock */
    r.playing = 0;
    rig_run(&r, 200);
    r.playing = 1;
    r.takes = 1;
    CHECK(rig_play(&r, 8000) == 1 && r.sets_asked == 2);
    rig_run(&r, 100);
    CHECK(r.c.st.sets == 1);

    /* a set of a little more than ten minutes that did not take: the clock's own running must not pass for it */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 3);
    r.peer[1].abs = r.abs + 630;
    rig_run(&r, 1100);
    r.takes = 0;
    CHECK(rig_poll(&r) == 1 && r.last_set.forward > COOP_CLOCK_THRESHOLD_S && r.last_set.forward < 700);
    rig_run(&r, 3300);
    CHECK(r.c.st.failed == 1 && !r.c.st.sets && r.c.stopped);
    r.takes = 1;

    /* a set that the game refused: counted, and the next try waits as for a set */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 3);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));
    coop_clock_denied(&r.c, r.now);
    CHECK(r.c.st.denied == 1 && !r.c.pending);
    at = r.now;
    again = 0;
    while (r.now - at < 4800 && !again) rig_run(&r, 17), again = coop_clock_poll(&r.c, r.now, r.accepted, &s);
    CHECK(!again);
    for (int i = 0; i < 100 && !again; i++) rig_run(&r, 17), again = coop_clock_poll(&r.c, r.now, r.accepted, &s);
    CHECK(again);
    CHECK(!r.c.st.failed && !r.c.stopped);

    /* a pause or a load while a set is under way is neither a success nor a failure */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 3);
    r.takes = 0;
    CHECK(rig_poll(&r) == 1 && r.c.pending);
    r.playing = 0;
    rig_run(&r, 4000);
    CHECK(!r.c.pending && !r.c.st.failed && !r.c.stopped && !r.c.st.sets);
    r.playing = 1;
    r.takes = 1;

    /* when the two times of day already agree, the total is taken without a set */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 9000, 3);
    r.peer[1].abs = r.abs;                                             /* its sky is ours */
    rig_run(&r, 1100);
    r.peer[1].send = 0, r.peer[1].runs = 0;
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    CHECK(r.c.st.aligned == 1);
    NEAR(r.c.total, r.peer[1].total, 150);                              /* adopted, carried on by the age of its message */
    CHECK(rig_play(&r, 4000) == 0);
    /* slightly behind in its day, far ahead in its total: the same sky too (no day is spent to go back a few minutes) */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 9000, 3);
    r.peer[1].abs = r.abs - 300;
    rig_run(&r, 1100);
    r.peer[1].send = 0, r.peer[1].runs = 0;
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s) && r.c.st.aligned == 1);
    CHECK(r.sets_asked == 0);

    /* a set across midnight is forward by a day minus the difference: the day is counted by the game, and the check sees it took */
    settled(&r, 2 * DAY + 20 * HOUR);
    lead_by(&r, 1, 9000, 3);
    r.peer[1].abs = r.abs + 8 * HOUR;                                   /* 04:00 tomorrow */
    rig_run(&r, 1100);
    CHECK(rig_poll(&r) == 1);
    CHECK(r.last_set.forward > 6 * HOUR && r.last_set.forward < 10 * HOUR && r.last_set.sec < 8 * HOUR);
    rig_run(&r, 17);
    CHECK(r.c.st.sets == 1 && day_of(r.abs) == 3);
    /* a member that is behind in the day but ahead in the total: forward by the rest of a day */
    settled(&r, 2 * DAY + 20 * HOUR);
    lead_by(&r, 1, 90000, 3);
    r.peer[1].abs = r.abs - 6 * HOUR;
    rig_run(&r, 1100);
    CHECK(rig_poll(&r) == 1 && r.last_set.forward > 17 * HOUR && r.last_set.forward < 19 * HOUR);
    rig_run(&r, 17);
    CHECK(r.c.st.sets == 1 && !r.c.st.failed);
    /* a set is never asked backward: forward is always more than 10 minutes and less than a day less 10 minutes */
    CHECK(r.last_set.forward > COOP_CLOCK_THRESHOLD_S && r.last_set.forward < DAY - COOP_CLOCK_THRESHOLD_S);
}

/* ---- the quiet times */
static void quiet(void) {
    current_case = "quiet";
    Rig r;
    CoopClockSet s;
    /* nothing is set in the five seconds after a load or a map change, however far ahead the member is */
    rig_init(&r, 1 * DAY + 8 * HOUR);
    r.peer[1].total = 50000, r.peer[1].abs = r.abs + 6 * HOUR, r.peer[1].send = 1;
    rig_run(&r, 4800);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    rig_run(&r, 400);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s));                /* the quiet time ended, the clock has run for more than two seconds */
    /* the same after a break in play */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 3);
    r.playing = 0;
    rig_run(&r, 100);
    r.abs += 3 * HOUR;
    r.playing = 1;
    rig_run(&r, 100);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    int got = 0;
    for (int i = 0; i < 100; i++) rig_run(&r, 100), got = got || coop_clock_poll(&r.c, r.now, r.accepted, &s);
    CHECK(got);
    /* after a set of this game's own, nothing is sent for three seconds */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 3);
    CoopClockMsg m;
    rig_out(&r, &m);
    CHECK(rig_poll(&r) == 1);
    rig_run(&r, 17);
    CHECK(r.c.st.sets == 1);
    CHECK(!rig_out(&r, &m));
    rig_run(&r, 2900);
    CHECK(!rig_out(&r, &m));
    rig_run(&r, 200);
    CHECK(rig_out(&r, &m));
    /* nothing sent while the set is under way */
    settled(&r, 1 * DAY + 8 * HOUR);
    lead_by(&r, 1, 5000, 3);
    r.takes = 0;
    CHECK(rig_poll(&r) == 1);
    rig_run(&r, 1500);
    CHECK(!rig_out(&r, &m));
}

/* ---- messages: replays, another session, forged totals */
static void messages(void) {
    current_case = "messages";
    Rig r;
    uint8_t b[COOP_MAX_MESSAGE];
    settled(&r, 3 * DAY);
    Peer *p = &r.peer[1];
    p->total = 5000, p->abs = 1000, p->seq = 50;
    CHECK(feed(&r, p) == COOP_CLOCK_TAKEN && r.c.st.taken == 1);
    const uint32_t seq = p->seq;
    size_t n = peer_bytes(p, b, sizeof b);
    p->seq = seq;                                                       /* the same counter again */
    CHECK(coop_clock_receive(&r.c, p->id, p->session, r.now, b, n) == COOP_CLOCK_TAKEN);
    CHECK(coop_clock_receive(&r.c, p->id, p->session, r.now + 10, b, n) == COOP_CLOCK_REPLAY && r.c.st.replayed == 1);
    p->seq = seq - 5;
    n = peer_bytes(p, b, sizeof b);                                     /* an older one */
    CHECK(coop_clock_receive(&r.c, p->id, p->session, r.now + 20, b, n) == COOP_CLOCK_REPLAY);
    p->seq = seq + 10;
    n = peer_bytes(p, b, sizeof b);
    CHECK(coop_clock_receive(&r.c, p->id, p->session, r.now + 30, b, n) == COOP_CLOCK_TAKEN);
    /* after three seconds of silence any counter starts a new baseline, as for POS */
    p->seq = 1;
    n = peer_bytes(p, b, sizeof b);
    CHECK(coop_clock_receive(&r.c, p->id, p->session, r.now + 5000, b, n) == COOP_CLOCK_TAKEN);
    /* another session starts again */
    p->seq = 1;
    n = peer_bytes(p, b, sizeof b);
    CHECK(coop_clock_receive(&r.c, p->id, p->session + 1, r.now + 5010, b, n) == COOP_CLOCK_TAKEN);
    CHECK(r.c.peer[2].session == p->session + 1);
    p->seq = 1;                                                         /* a new session's first message is a baseline, whatever came before */
    p->total = 9000000;
    n = peer_bytes(p, b, sizeof b);
    CHECK(coop_clock_receive(&r.c, p->id, p->session + 2, r.now + 5020, b, n) == COOP_CLOCK_TAKEN && r.c.st.refused == 0);
    /* not a message, no member, no session */
    CHECK(coop_clock_receive(&r.c, p->id, p->session, r.now, b, n - 1) == COOP_CLOCK_BAD && r.c.st.bad == 1);
    p->seq = 77;
    n = peer_bytes(p, b, sizeof b);
    CHECK(coop_clock_receive(&r.c, 0, p->session, r.now, b, n) == COOP_CLOCK_BAD);
    CHECK(coop_clock_receive(&r.c, 9, p->session, r.now, b, n) == COOP_CLOCK_BAD);
    CHECK(coop_clock_receive(&r.c, -1, p->session, r.now, b, n) == COOP_CLOCK_BAD);
    CHECK(coop_clock_receive(&r.c, p->id, 0, r.now, b, n) == COOP_CLOCK_BAD);
    memset(b, 0xff, sizeof b);
    CHECK(coop_clock_receive(&r.c, p->id, p->session, r.now, b, 40) == COOP_CLOCK_BAD);

    /* a total that grew faster than any clock, above everything this game knows: refused, counted, and it leads nobody */
    CoopClockSet s;
    settled(&r, 3 * DAY);
    p = &r.peer[1];
    p->total = 100000, p->abs = 5 * HOUR, p->runs = 0, p->send = 0;
    CHECK(feed(&r, p) == COOP_CLOCK_TAKEN);
    rig_run(&r, 1000);
    p->total += 120;
    CHECK(feed(&r, p) == COOP_CLOCK_TAKEN);                             /* an ordinary second */
    rig_run(&r, 1000);
    p->total += 900000;                                                 /* 250 hours in one second */
    CHECK(feed(&r, p) == COOP_CLOCK_REFUSED && r.c.st.refused == 1);
    CHECK(!coop_clock_poll(&r.c, r.now, r.accepted, &s));
    rig_run(&r, 1000);
    p->total += 120;                                                    /* an ordinary second after it: it is the member's baseline now */
    CHECK(feed(&r, p) == COOP_CLOCK_TAKEN && r.c.st.refused == 1);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s) && s.member == 2);
    /* the growth a song or a bed makes (up to 36 hours) is plausible, a day and a half more is not */
    settled(&r, 3 * DAY);
    p = &r.peer[1];
    p->total = 100000, p->abs = 5 * HOUR, p->runs = 0, p->send = 0;
    feed(&r, p);
    rig_run(&r, 1000);
    p->total += 120 + 12 * HOUR;
    CHECK(feed(&r, p) == COOP_CLOCK_TAKEN);
    rig_run(&r, 1000);
    p->total += 120 + 36 * HOUR + 480;
    CHECK(feed(&r, p) == COOP_CLOCK_REFUSED);
    /* what a member that adopted a leader's total shows (a jump it did not make itself) is not refused: it is not above what is known */
    settled(&r, 3 * DAY);
    r.peer[1].total = r.c.total + 600000, r.peer[1].abs = 5 * HOUR, r.peer[1].runs = 1, r.peer[1].send = 1, r.peer[1].next_ms = r.now;
    r.peer[2].total = 1000, r.peer[2].abs = 3 * HOUR, r.peer[2].runs = 1, r.peer[2].send = 1, r.peer[2].next_ms = r.now;
    rig_run(&r, 2100);
    CHECK(r.c.st.refused == 0);
    r.peer[2].total = r.peer[1].total - 100;                            /* it caught up with the member that leads */
    rig_run(&r, 1000);
    CHECK(r.c.st.refused == 0 && r.c.st.taken >= 6);
    /* a total that goes down is a new baseline, never a refusal */
    settled(&r, 3 * DAY);
    p = &r.peer[1];
    p->total = 500000, p->abs = 3 * HOUR, p->runs = 0, p->send = 0;
    feed(&r, p);
    rig_run(&r, 1000);
    p->total = 400;
    CHECK(feed(&r, p) == COOP_CLOCK_TAKEN && r.c.st.refused == 0);
    CHECK(!r.c.peer[2].advanced);
    /* a total of the largest size is bounded arithmetic, not an overflow */
    settled(&r, 3 * DAY);
    p = &r.peer[1];
    p->total = UINT64_MAX - 5, p->abs = 3 * HOUR, p->runs = 0, p->send = 0;
    feed(&r, p);
    rig_run(&r, 1000);
    p->total = UINT64_MAX;
    feed(&r, p);
    rig_run(&r, 1000);
    CHECK(coop_clock_poll(&r.c, r.now, r.accepted, &s) || r.c.st.aligned || r.c.st.refused);
    r.c.total = UINT64_MAX - 100;
    rig_run(&r, 1000);
    CHECK(r.c.total >= UINT64_MAX - 100);                               /* never wraps to nothing */
}

/* ---- the layer off, and starting again */
static void switched(void) {
    current_case = "switched";
    Rig r;
    uint8_t b[COOP_MAX_MESSAGE];
    CoopClock c;
    coop_clock_init(&c);
    CHECK(!c.on);
    CoopClockLook l = {.now_ms = 1000, .valid = 1, .playing = 1, .sec = 0, .day = 0, .area = "Field"};
    coop_clock_look(&c, &l);
    CHECK(!c.have && !c.playing);                                       /* a layer that is off reads nothing */
    CoopClockMsg m = {.flags = COOP_CLOCK_RUNNING, .seq = 1, .total = 1, .sec = 5, .day = 0};
    snprintf(m.area, sizeof m.area, "Field");
    const size_t n = coop_clock_pack(b, sizeof b, &m);
    CHECK(coop_clock_receive(&c, 2, 5, 1000, b, n) == COOP_CLOCK_OFF && !c.peer[2].any && !c.st.taken);
    CHECK(!coop_clock_outgoing(&c, 1000, b, sizeof b));
    CoopClockSet s;
    CHECK(!coop_clock_poll(&c, 1000, 0xfe, &s));
    /* on and off drops what was kept */
    settled(&r, 5 * DAY);
    lead_by(&r, 1, 4000, 3);
    CHECK(r.c.peer[2].any && r.c.total > 0);
    const uint32_t seq = r.c.seq;
    coop_clock_set_enabled(&r.c, 0);
    CHECK(!r.c.on && !r.c.peer[2].any && r.c.total == 0 && !r.c.have && r.c.seq == seq);
    coop_clock_set_enabled(&r.c, 0);                                    /* twice is the same */
    CHECK(!r.c.on && r.c.seq == seq);
    coop_clock_set_enabled(&r.c, 1);
    CHECK(r.c.on && r.c.total == 0);
    coop_clock_set_enabled(&r.c, 1);
    CHECK(r.c.on);
    /* a game that has just started never leads a group: its total starts at 0 */
    Rig fresh;
    rig_init(&fresh, 6 * DAY);
    rig_run(&fresh, 2000);
    CHECK(fresh.c.total < 300);
}

/* ---- two and three games against each other */
typedef struct {
    Rig g;
    uint64_t abs_start;
    int id;
    uint64_t session;
    uint64_t pause_until;
    unsigned sets;
    uint64_t last_set_ms;
    uint32_t forwards[64];
    int n_forwards;
} Player;

typedef struct { uint64_t at; int to, from; size_t n; uint8_t b[COOP_MAX_MESSAGE]; } Wire;

typedef struct {
    Player p[3];
    int n;
    uint64_t now;
    Wire q[256];
    int nq;
    unsigned latency;
    int set_before_5s;
    int backward;
    uint64_t last_total[3];
    int total_down;
} World;

static void world_init(World *w, int n, const uint64_t *abs, unsigned latency) {
    memset(w, 0, sizeof *w);
    w->n = n, w->latency = latency, w->now = 2000000;
    for (int i = 0; i < n; i++) {
        Player *p = &w->p[i];
        rig_init(&p->g, abs[i]);
        p->g.now = w->now;
        p->id = i + 1, p->session = 1000u + (unsigned)i;
        p->abs_start = abs[i];
    }
}

static void world_send(World *w, int from, const uint8_t *b, size_t n) {
    for (int to = 0; to < w->n; to++) {
        if (to == from) continue;
        if (w->nq < 256) {
            Wire *q = &w->q[w->nq++];
            q->at = w->now + w->latency, q->to = to, q->from = from, q->n = n;
            memcpy(q->b, b, n);
        }
    }
}

static void world_step(World *w, unsigned ms) {
    w->now += ms;
    for (int i = 0; i < w->n; i++) {
        Player *p = &w->p[i];
        Rig *r = &p->g;
        r->now = w->now - ms;
        const int paused = w->now < p->pause_until;
        r->playing = !paused;
        if (r->runs && !paused) r->acc += (uint64_t)ms * COOP_CLOCK_RATE, r->abs += r->acc / 1000, r->acc %= 1000;
        r->now = w->now;
        if (r->event || !paused || r->c.playing) rig_look(r);
        if (r->c.total < w->last_total[i] && r->c.on) w->total_down = 1;
        w->last_total[i] = r->c.total;
        uint8_t b[COOP_MAX_MESSAGE];
        const size_t n = paused ? 0 : coop_clock_outgoing(&r->c, w->now, b, sizeof b);
        if (n) world_send(w, i, b, n);
        if (paused) continue;
        CoopClockSet s;
        if (coop_clock_poll(&r->c, w->now, r->accepted & ~(1u << p->id), &s)) {
            const uint64_t before = r->abs;
            apply_set(r, &s);
            coop_clock_issued(&r->c, w->now, &s);
            if (p->sets && w->now - p->last_set_ms < COOP_CLOCK_SET_EVERY_MS) w->set_before_5s = 1;
            p->sets++, p->last_set_ms = w->now;
            if (s.forward <= COOP_CLOCK_THRESHOLD_S || s.forward >= DAY - COOP_CLOCK_THRESHOLD_S || r->abs < before) w->backward = 1;
            if (p->n_forwards < 64) p->forwards[p->n_forwards++] = s.forward;
        }
    }
    for (int k = 0; k < w->nq;) {
        Wire *q = &w->q[k];
        if (q->at <= w->now) {
            Player *to = &w->p[q->to];
            const int cooked = to->g.c.on ? coop_clock_receive(&to->g.c, q->from + 1, w->p[q->from].session, w->now, q->b, q->n) : 0;
            (void)cooked;
            memmove(q, q + 1, (size_t)(w->nq - k - 1) * sizeof *q);
            w->nq--;
        } else {
            k++;
        }
    }
}
static void world_run(World *w, unsigned ms) {
    for (unsigned done = 0; done < ms; done += 17) world_step(w, 17);
}

static void pair(void) {
    current_case = "pair";
    /* two games whose totals started apart and whose skies are half a day apart: one alignment, and then they stay together */
    World w;
    const uint64_t start[2] = {1 * DAY + 12 * HOUR, 5 * DAY + 0 * HOUR};
    world_init(&w, 2, start, 80);
    w.p[1].g.c.total = 0;
    w.p[1].g.c.total = 0;
    world_run(&w, 4000);
    /* B has been running ten times as long as A, so its total is higher: give it the head start a longer run would have made */
    w.p[1].g.c.total += 400000;
    world_run(&w, 20000);
    CHECK(w.p[0].sets == 1 && w.p[1].sets == 0);                        /* the one that lags follows, once */
    NEAR(sec_of(w.p[0].g.abs), sec_of(w.p[1].g.abs), COOP_CLOCK_THRESHOLD_S);
    NEAR((int64_t)w.p[0].g.c.total, (int64_t)w.p[1].g.c.total, 400);
    world_run(&w, 120000);
    CHECK(w.p[0].sets == 1 && w.p[1].sets == 0);                        /* no ping-pong of a day */
    NEAR(sec_of(w.p[0].g.abs), sec_of(w.p[1].g.abs), 60);
    /* B pauses for ten seconds: A runs on, and B follows when it is back */
    w.p[1].pause_until = w.now + 10000;
    world_run(&w, 9000);
    world_run(&w, 100);
    world_run(&w, 1100);
    world_run(&w, 100);
    world_run(&w, 20000);
    CHECK(w.p[1].sets == 1 && w.p[0].sets == 1);
    NEAR(sec_of(w.p[0].g.abs), sec_of(w.p[1].g.abs), 120);
    NEAR((int64_t)w.p[0].g.c.total, (int64_t)w.p[1].g.c.total, 400);
    /* A plays a song (12 hours at once): B follows */
    w.p[0].g.abs += 12 * HOUR;
    world_run(&w, 20000);
    CHECK(w.p[1].sets == 2 && w.p[0].sets == 1);
    NEAR(sec_of(w.p[0].g.abs), sec_of(w.p[1].g.abs), 120);
    /* the same in the other direction, a bed on B's side: A follows */
    w.p[1].g.abs += 8 * HOUR;
    world_run(&w, 20000);
    CHECK(w.p[0].sets == 2 && w.p[1].sets == 2);
    NEAR(sec_of(w.p[0].g.abs), sec_of(w.p[1].g.abs), 120);
    CHECK(!w.set_before_5s && !w.backward && !w.total_down);
    for (int i = 0; i < 2; i++) CHECK(w.p[i].g.c.st.failed == 0 && w.p[i].g.c.st.denied == 0 && w.p[i].g.c.st.refused == 0 && w.p[i].g.c.st.local_refused == 0);
    CHECK(w.p[0].g.c.st.jumps == 1 && w.p[1].g.c.st.jumps == 1);

    /* in different maps they keep their own clocks, and meet at the next arrival */
    const uint64_t start2[2] = {1 * DAY + 12 * HOUR, 4 * DAY + 3 * HOUR};
    world_init(&w, 2, start2, 60);
    w.p[1].g.c.total = 0;
    snprintf(w.p[1].g.area, sizeof w.p[1].g.area, "Forest");
    world_run(&w, 4000);
    w.p[1].g.c.total += 300000;
    world_run(&w, 30000);
    CHECK(w.p[0].sets == 0 && w.p[1].sets == 0);
    CHECK(sec_of(w.p[0].g.abs) != sec_of(w.p[1].g.abs));
    snprintf(w.p[1].g.area, sizeof w.p[1].g.area, "Field");           /* B walks in; the map change stops its clock a moment */
    w.p[1].pause_until = w.now + 1500;
    world_run(&w, 30000);
    CHECK(w.p[0].sets == 1 && w.p[1].sets == 0);
    NEAR(sec_of(w.p[0].g.abs), sec_of(w.p[1].g.abs), COOP_CLOCK_THRESHOLD_S);

    /* three games: the one furthest ahead is followed by both */
    const uint64_t start3[3] = {2 * DAY + 6 * HOUR, 2 * DAY + 14 * HOUR, 6 * DAY + 20 * HOUR};
    world_init(&w, 3, start3, 50);
    w.p[0].g.c.total = 0, w.p[1].g.c.total = 0, w.p[2].g.c.total = 0;
    world_run(&w, 3000);
    w.p[1].g.c.total += 150000;
    w.p[2].g.c.total += 600000;
    world_run(&w, 40000);
    CHECK(w.p[2].sets == 0 && w.p[0].sets >= 1 && w.p[1].sets >= 1);
    NEAR(sec_of(w.p[0].g.abs), sec_of(w.p[2].g.abs), 120);
    NEAR(sec_of(w.p[1].g.abs), sec_of(w.p[2].g.abs), 120);
    CHECK(!w.set_before_5s && !w.backward && !w.total_down);

    /* a game whose clock never runs is neither set nor followed; the other two agree between them */
    world_init(&w, 3, start3, 50);
    w.p[2].g.runs = 0;
    world_run(&w, 3000);
    w.p[0].g.c.total += 50000;
    world_run(&w, 40000);
    CHECK(w.p[2].sets == 0 && w.p[1].sets == 1 && w.p[0].sets == 0);
    CHECK(!coop_clock_running(&w.p[2].g.c, w.now));
}

/* random worlds: pauses, loads, events, songs, changes of map, a slow and a lossy link; what must hold whatever happens */
static uint64_t rng_state;
static uint32_t rnd(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(rng_state >> 33);
}

/* ---- the join: a game that meets the room for the first time moves its clock once to the room's hour (docs/coop.md, Shared day and night) */
/* a settled game that has not met anyone: self id 1, the maker is `maker` (a member id) */
static void joiner(Rig *r, uint64_t abs, int maker) {
    settled(r, abs);
    r->c.joined = 0;
    coop_clock_room(&r->c, 1, maker);
}
static uint32_t gap_s(uint32_t a, uint32_t b) { const uint32_t d = (a + DAY - b) % DAY; return d < DAY - d ? d : DAY - d; }

static void joining(void) {
    current_case = "joining";
    Rig r;
    /* the clocks 11 hours apart and the totals within five real seconds of each other (the hold that found the gap): the joiner goes forward to the maker's hour, once,
       the shortest way forward round the day */
    joiner(&r, 2 * DAY + 8 * HOUR, 2);
    lead_by(&r, 1, 100, 3);                                             /* (the member's sky is six hours on from this game's) */
    CHECK(rig_play(&r, 2000) == 1 && r.sets_asked == 1 && r.last_member == 2);
    CHECK(r.last_set.forward > 5 * HOUR && r.last_set.forward < 7 * HOUR);
    rig_play(&r, 8000);
    NEAR(gap_s(sec_of(r.abs), sec_of(r.peer[1].abs)), 0, 40);
    CHECK(r.c.total >= r.peer[1].total - 400);                          /* never below the room's: adopted, not lowered */
    CHECK(rig_play(&r, 60000) == 0 && r.sets_asked == 1);              /* one set per join: nothing more, no ping-pong */
    /* the room's hour is behind this game's: the shortest forward distance round the day, so at most a day */
    joiner(&r, 2 * DAY + 20 * HOUR, 2);
    lead_by(&r, 1, 100, 3);                                             /* its hour is 02:00 the next day: earlier on the dial, six hours on */
    CHECK(rig_play(&r, 2000) == 1 && r.last_set.forward > 5 * HOUR && r.last_set.forward < 7 * HOUR && r.last_set.sec < r.last_set.from_sec);
    rig_play(&r, 8000);
    NEAR(gap_s(sec_of(r.abs), sec_of(r.peer[1].abs)), 0, 40);
    /* every total equal and this game is the maker: it is the room's hour, nothing moves; the rule after the join is the old one */
    joiner(&r, 2 * DAY + 8 * HOUR, 1);
    lead_by(&r, 1, 0, 3);
    r.peer[1].abs = r.abs + 11 * HOUR;
    CHECK(rig_play(&r, 8000) == 0 && r.sets_asked == 0 && r.c.joined == 1);
    lead_by(&r, 1, 1500, 3);                                            /* and a lead of more than five seconds later moves it as before */
    CHECK(rig_play(&r, 3000) == 1);
    /* the joiner is already ahead: it is the room's hour, however the maker's total compares within the five seconds, and a lower total moves nothing */
    joiner(&r, 2 * DAY + 8 * HOUR, 2);
    lead_by(&r, 1, -5000, 3);
    r.peer[1].abs = r.abs + 11 * HOUR;
    CHECK(rig_play(&r, 8000) == 0 && r.sets_asked == 0 && r.c.joined == 1);
    /* a clearly higher total is the room's hour whoever made the room (the maker is this game) */
    joiner(&r, 2 * DAY + 8 * HOUR, 1);
    lead_by(&r, 1, 5000, 3);
    r.peer[1].abs = r.abs + 11 * HOUR;
    CHECK(rig_play(&r, 2000) == 1 && r.last_member == 2);
    /* the same sky already and a total a little below the member's own: nothing is set, and the total is not lowered to the member's */
    joiner(&r, 2 * DAY + 8 * HOUR, 2);
    r.peer[1].total = r.c.total - 200;
    r.peer[1].abs = r.abs;
    r.peer[1].runs = r.peer[1].send = 1;
    r.peer[1].flags = COOP_CLOCK_RUNNING;
    r.peer[1].next_ms = r.now;
    rig_run(&r, 3000);
    const uint64_t before_align = r.c.total;
    CHECK(rig_play(&r, 2000) == 0 && r.sets_asked == 0 && r.c.joined == 1);
    CHECK(r.c.total + 40 >= before_align + 2000 * COOP_CLOCK_RATE / 1000);
    /* nobody to meet yet: the join waits for the first member that counts (same map, running, in no event) */
    joiner(&r, 2 * DAY + 8 * HOUR, 2);
    CHECK(rig_play(&r, 5000) == 0 && r.c.joined == 0);
    /* the layer off (the rule not signed, a player who does not follow): nothing is set */
    joiner(&r, 2 * DAY + 8 * HOUR, 2);
    coop_clock_set_enabled(&r.c, 0);
    lead_by(&r, 1, 100, 3);
    r.peer[1].abs = r.abs + 11 * HOUR;
    CHECK(rig_play(&r, 5000) == 0 && r.sets_asked == 0);
    /* a join during a load or a change of map, and before Link stands in an event: the clock layer waits as it always does, then the one set is made */
    joiner(&r, 2 * DAY + 8 * HOUR, 2);
    lead_by(&r, 1, 100, 3);
    r.peer[1].abs = r.abs + 11 * HOUR;
    r.playing = 0;
    CHECK(rig_play(&r, 4000) == 0 && r.sets_asked == 0 && r.c.joined == 0);
    r.playing = 1;
    r.event = 1;
    CHECK(rig_play(&r, 8000) == 0 && r.sets_asked == 0 && r.c.joined == 0);
    r.event = 0;
    CHECK(rig_play(&r, 12000) == 1 && r.sets_asked == 1);
    rig_play(&r, 30000);
    CHECK(r.sets_asked == 1);
    /* a rejoin (the layer starts again: the room was left and entered, or the rule changed and was accepted again) is a join of its own: one more set, and one only */
    coop_clock_set_enabled(&r.c, 0);
    coop_clock_set_enabled(&r.c, 1);                                    /* (the room's ids are kept: the view says them, not the switch) */
    r.peer[1].abs += 5 * HOUR;
    r.peer[1].total = 0;                                                /* (this game's total starts again from 0 with the layer: the totals are the same, so the maker's hour decides) */
    r.peer[1].session++;
    r.playing = 0;
    rig_run(&r, 1000);
    r.playing = 1;
    rig_run(&r, COOP_CLOCK_QUIET_LOAD_MS + COOP_CLOCK_RUNNING_MS + 1000);
    CHECK(r.c.joined == 0 || r.sets_asked >= 1);
    rig_play(&r, 12000);
    CHECK(r.sets_asked == 2);
    rig_play(&r, 30000);
    CHECK(r.sets_asked == 2);

    /* three games, the room's maker and two joiners at once, every total the same (nobody has lived longer): the two joiners go to the maker's hour, once each, the maker is
       not touched, no total falls and nobody sets twice within five seconds (no ping-pong) */
    World w;
    const uint64_t start[3] = {1 * DAY + 12 * HOUR, 3 * DAY + 22 * HOUR, 6 * DAY + 5 * HOUR};
    world_init(&w, 3, start, 80);
    for (int i = 0; i < 3; i++) {
        w.p[i].g.c.joined = 0;
        coop_clock_room(&w.p[i].g.c, w.p[i].id, 1);
    }
    world_run(&w, 40000);
    CHECK(w.p[0].sets == 0 && w.p[1].sets == 1 && w.p[2].sets == 1);
    NEAR(gap_s(sec_of(w.p[1].g.abs), sec_of(w.p[0].g.abs)), 0, 120);
    NEAR(gap_s(sec_of(w.p[2].g.abs), sec_of(w.p[0].g.abs)), 0, 120);
    CHECK(!w.total_down && !w.set_before_5s && !w.backward);
    world_run(&w, 120000);
    CHECK(w.p[0].sets == 0 && w.p[1].sets == 1 && w.p[2].sets == 1);
    NEAR((int64_t)w.p[1].g.c.total, (int64_t)w.p[0].g.c.total, 600);
    /* two games, the same: the joiner (id 2) follows the maker (id 1), and the totals afterwards are the same to within the five seconds */
    const uint64_t start2[2] = {1 * DAY + 12 * HOUR, 5 * DAY + 0 * HOUR};
    world_init(&w, 2, start2, 80);
    for (int i = 0; i < 2; i++) {
        w.p[i].g.c.joined = 0;
        coop_clock_room(&w.p[i].g.c, w.p[i].id, 1);
    }
    world_run(&w, 30000);
    CHECK(w.p[0].sets == 0 && w.p[1].sets == 1);
    NEAR(gap_s(sec_of(w.p[0].g.abs), sec_of(w.p[1].g.abs)), 0, 120);
    NEAR((int64_t)w.p[0].g.c.total, (int64_t)w.p[1].g.c.total, 600);
    CHECK(!w.total_down && !w.set_before_5s);
}

static void random_worlds(void) {
    current_case = "random";
    unsigned total_sets = 0, total_jumps = 0, total_aligned = 0, total_taken = 0;
    for (unsigned seed = 1; seed <= 24; seed++) {
        rng_state = seed * 7919u;
        World w;
        const int n = 2 + (int)(rnd() % 2);
        uint64_t start[3];
        for (int i = 0; i < 3; i++) start[i] = (uint64_t)(rnd() % (COOP_CLOCK_DAYS * DAY));
        world_init(&w, n, start, 20 + rnd() % 150);
        for (int i = 0; i < n; i++) w.p[i].g.c.total = rnd() % 200000;
    unsigned seed_sets = 0;
        for (int step = 0; step < 480; step++) {
            const uint32_t roll = rnd() % 100;
            Player *p = &w.p[rnd() % (unsigned)n];
            if (roll < 4) p->pause_until = w.now + 1000 + rnd() % 20000;                /* a pause */
            else if (roll < 6) p->g.abs += (uint64_t)(1 + rnd() % 12) * HOUR;          /* a song or a bed */
            else if (roll < 8) p->g.event = !p->g.event;
            else if (roll < 10) snprintf(p->g.area, sizeof p->g.area, "%s", rnd() % 2 ? "Field" : "Forest");
            else if (roll < 11) p->g.runs = !p->g.runs;
            else if (roll < 12) { p->g.abs = rnd() % (COOP_CLOCK_DAYS * DAY); p->pause_until = w.now + 2000; }   /* a load of another save */
            world_run(&w, 500);
        }
        for (int i = 0; i < n; i++)
            seed_sets += w.p[i].sets, total_jumps += w.p[i].g.c.st.jumps, total_aligned += w.p[i].g.c.st.aligned, total_taken += w.p[i].g.c.st.taken;
        total_sets += seed_sets;
        if (w.set_before_5s || w.backward || w.total_down) {
            fprintf(stderr, "FAIL: seed %u: set_before_5s %d, backward %d, total_down %d\n", seed, w.set_before_5s, w.backward, w.total_down);
            failures++;
        }
        for (int i = 0; i < n; i++) {
            if (w.p[i].g.c.st.failed) {
                fprintf(stderr, "FAIL: seed %u: a set did not take in game %d\n", seed, i);
                failures++;
            }
        }
    }
    printf("random worlds: 24 seeds, %u sets asked, %u clocks adopted without a set, %u big steps, %u messages taken\n", total_sets, total_aligned, total_jumps, total_taken);
    CHECK(total_sets >= 30 && total_jumps >= 30 && total_taken >= 2000);   /* the worlds exercised the rules */
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*fn)(void); } cases[] = {
        {"wire", wire}, {"rule", rule}, {"forward", forward}, {"total", total}, {"running", running}, {"sending", sending},
        {"deciding", deciding}, {"sets", sets}, {"quiet", quiet}, {"messages", messages}, {"switched", switched}, {"pair", pair}, {"joining", joining},
        {"random", random_worlds},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++)
        if (argc < 2 || !strcmp(argv[1], cases[i].name)) cases[i].fn();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("PASS: shared day and night, the engine: wire, rule, total, running, sending, deciding, sets, quiet times, messages, switching, two and three games, random worlds");
    return 0;
}
