// Fuzz harness: co-op's shared day and night (host/coop_clock.c): the clock message from the wire, this game's own readings of
// its clock, the members' messages, who counts, when this game sets its clock, and what it sends.
//
// Input: a settings byte (bit 0: the layer starts on), then operations until the input ends or 300 are done:
//    0 raw       a member's bytes as they came (member 0..9, session, bytes): the parser's verdict; a message that parses packs again to the
//                bytes it came from
//    1 message   a member's message made from fields (flags, counter, total, time of day, day, map bytes) and taken
//    2 look      a reading of this game's clock (time, whether it is readable, being played, an event, time of day, day, map bytes)
//    3 poll      who is accepted (a mask); when a set is asked it is in range and for an accepted member; then it is issued, denied or left
//    4 send      this game's message into a buffer of a size the input names: when one is made it parses, and says what the engine says
//    5 switch    the layer on or off
//    6 time      the clock goes on by up to 70 seconds
// Checked: no operation reads or writes out of bounds (AddressSanitizer, UBSan); a message that parses packs again to its own bytes; a
// message that is made parses and carries what the engine had; a set asked is forward by more than ten minutes and less than a day
// less ten, to a time of day of the day, for an accepted member; this game's total never goes down while the layer stays on; the
// counters never go down; every map name kept is printable and ends; a set under way means a game being played.
#include <string.h>

#include "../../host/coop_clock.c"
#include "fuzz_common.h"

static int printable_name(const char *s) {
    size_t n = 0;
    while (n <= COOP_POS_TEXT && s[n]) {
        if ((unsigned char)s[n] < 0x20 || (unsigned char)s[n] > 0x7e) return 0;
        n++;
    }
    return n <= COOP_POS_TEXT && !s[n];
}

static void check_state(const CoopClock *c, uint64_t last_total, const CoopClockStats *before) {
    FZ_REQUIRE(printable_name(c->area) && printable_name(c->sent_area), "a map name is kept printable and ended");
    for (int id = 0; id <= COOP_MAX_MEMBERS; id++) {
        const CoopClockPeer *p = &c->peer[id];
        FZ_REQUIRE(!p->any || (id >= 1 && p->session && printable_name(p->area) && p->sec < COOP_CLOCK_DAY_S && p->day < COOP_CLOCK_DAYS &&
                               !(p->flags & ~COOP_CLOCK_FLAGS)),
                   "a member kept is a member 1..8 in a session, with a time of day and a map of a message that parsed");
    }
    FZ_REQUIRE(!c->pending || c->playing, "a set under way means a game being played");
    FZ_REQUIRE(c->total >= last_total, "the total never goes down while the layer is on (%llu < %llu)", (unsigned long long)c->total,
               (unsigned long long)last_total);
    FZ_REQUIRE(c->st.taken >= before->taken && c->st.replayed >= before->replayed && c->st.bad >= before->bad &&
                   c->st.refused >= before->refused && c->st.local_refused >= before->local_refused && c->st.jumps >= before->jumps &&
                   c->st.sets >= before->sets && c->st.aligned >= before->aligned && c->st.denied >= before->denied &&
                   c->st.failed >= before->failed,
               "the counters never go down");
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn in = fz_in(data, size);
    CoopClock c;
    coop_clock_init(&c);
    uint64_t now = 1000, last_total = 0;
    if (fz_u8(&in) & 1) coop_clock_set_enabled(&c, 1);
    for (int op = 0; op < 300 && fz_left(&in); op++) {
        const CoopClockStats before = c.st;
        const int on_before = c.on;
        switch (fz_u8(&in) % 7) {
        case 0: {
            const int member = fz_u8(&in) % 10;
            const uint64_t session = fz_u8(&in) % 4;
            uint8_t raw[COOP_MAX_MESSAGE];
            const size_t n = fz_blob(&in, raw, sizeof raw);
            CoopClockMsg m;
            if (coop_clock_parse(raw, n, &m)) {
                uint8_t again[COOP_MAX_MESSAGE];
                FZ_REQUIRE(coop_clock_pack(again, sizeof again, &m) == n && !memcmp(again, raw, n), "a message that parses packs again to its bytes");
            }
            const int r = coop_clock_receive(&c, member, session, now, raw, n);
            FZ_REQUIRE(r == COOP_CLOCK_TAKEN || r == COOP_CLOCK_OFF || r == COOP_CLOCK_BAD || r == COOP_CLOCK_REPLAY || r == COOP_CLOCK_REFUSED,
                       "a verdict is one of the five (%d)", r);
            FZ_REQUIRE(!c.on ? r == COOP_CLOCK_OFF : 1, "a layer that is off takes nothing");
            break;
        }
        case 1: {
            CoopClockMsg m = {0};
            const int member = 1 + fz_u8(&in) % COOP_MAX_MEMBERS;
            const uint64_t session = 1 + fz_u8(&in) % 3;
            m.flags = fz_u8(&in) & COOP_CLOCK_FLAGS;
            m.seq = fz_u32(&in) % 64;
            m.total = fz_u64(&in) >> (fz_u8(&in) % 64);
            m.sec = fz_u32(&in) % COOP_CLOCK_DAY_S;
            m.day = fz_u8(&in) % COOP_CLOCK_DAYS;
            uint8_t name[COOP_POS_TEXT + 1];
            const size_t len = fz_blob(&in, name, sizeof name);
            memcpy(m.area, name, len);
            uint8_t b[COOP_MAX_MESSAGE];
            const size_t n = coop_clock_pack(b, sizeof b, &m);
            if (n) {
                CoopClockMsg back;
                FZ_REQUIRE(coop_clock_parse(b, n, &back) && back.total == m.total && back.seq == m.seq && back.sec == m.sec &&
                               back.day == m.day && back.flags == m.flags && !strcmp(back.area, m.area),
                           "a message that is made parses to what it was made from");
                (void)coop_clock_receive(&c, member, session, now, b, n);
            }
            break;
        }
        case 2: {
            now += fz_u16(&in) % 400;
            const uint8_t bits = fz_u8(&in);
            uint8_t name[64];
            const size_t len = fz_blob(&in, name, sizeof name);
            char area[65];
            memcpy(area, name, len), area[len] = 0;
            CoopClockLook l = {.now_ms = now, .valid = bits & 1, .playing = bits >> 1 & 1, .event = bits >> 2 & 1,
                               .sec = fz_u32(&in) % (COOP_CLOCK_DAY_S + (bits >> 3 & 1 ? 100 : 0)), .day = fz_u8(&in) % (COOP_CLOCK_DAYS + (bits >> 4 & 1)), .area = bits >> 5 & 1 ? NULL : area};
            coop_clock_look(&c, &l);
            break;
        }
        case 3: {
            const uint32_t accepted = fz_u16(&in) & 0x1ff;
            const uint8_t what = fz_u8(&in);
            CoopClockSet s;
            if (coop_clock_poll(&c, now, accepted, &s)) {
                FZ_REQUIRE(s.member >= 1 && s.member <= COOP_MAX_MEMBERS && (accepted >> s.member & 1), "a set is for an accepted member");
                FZ_REQUIRE(s.sec < COOP_CLOCK_DAY_S && s.from_sec < COOP_CLOCK_DAY_S && s.from_day < COOP_CLOCK_DAYS, "a set is to a time of day of the day");
                FZ_REQUIRE(s.forward > COOP_CLOCK_THRESHOLD_S && s.forward < COOP_CLOCK_DAY_S - COOP_CLOCK_THRESHOLD_S,
                           "a set is forward by more than ten minutes and less than a day less ten (%u)", s.forward);
                FZ_REQUIRE(s.forward == (s.sec + COOP_CLOCK_DAY_S - s.from_sec) % COOP_CLOCK_DAY_S, "the distance is the distance");
                FZ_REQUIRE(s.total > c.total, "a set is for a member that is ahead");
                if (what % 3 == 0) coop_clock_issued(&c, now, &s);
                else if (what % 3 == 1) coop_clock_denied(&c, now);
            }
            break;
        }
        case 4: {
            uint8_t b[COOP_MAX_MESSAGE];
            const size_t cap = fz_u8(&in) % 80;
            const uint64_t total = c.total;
            const uint32_t seq = c.seq;
            const size_t n = coop_clock_outgoing(&c, now, b, cap);
            if (n) {
                CoopClockMsg m;
                FZ_REQUIRE(n <= cap && coop_clock_parse(b, n, &m), "a message that is sent parses");
                FZ_REQUIRE(m.total == total && m.seq == seq + 1 + (seq + 1 == 0) && !strcmp(m.area, c.area) && m.sec == c.sec && m.day == c.day,
                           "a message that is sent says what the engine has");
                FZ_REQUIRE(c.on && c.playing && c.have && !c.pending, "a message is sent only by a game being played with a clock to say");
            } else {
                FZ_REQUIRE(c.seq == seq, "no message, no counter");
            }
            break;
        }
        case 5:
            coop_clock_set_enabled(&c, fz_u8(&in) & 1);
            break;
        case 6:
            now += fz_u32(&in) % 70000;
            break;
        }
        const CoopClockStats none = {0};
        const int switched = !on_before || !c.on;   // a layer that was switched drops what it kept, the counters too
        if (switched) last_total = 0;
        check_state(&c, last_total, switched ? &none : &before);
        last_total = c.on ? c.total : 0;
    }
    return 0;
}
