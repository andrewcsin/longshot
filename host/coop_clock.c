// SPDX-License-Identifier: GPL-3.0-or-later
//
// Co-op's shared day and night, the game-free part (coop_clock.h says what it decides and why).
// Ported from daurosk/oot-remake-multiplayer 866b2b86, lichii/hook/coop_time_sync.cpp (SPDX-License-Identifier:
// GPL-3.0-or-later), translated to C and fitted to Longshot co-op's consent rules: its guards, not its host or its nudge.
#include "coop_clock.h"

#include <string.h>

enum { RATE_DEN = 1000 };

static uint64_t add_sat(uint64_t a, uint64_t b) { return a + b < a ? UINT64_MAX : a + b; }
// What a clock that runs at 120 game seconds a real second moves in ms of real time.
static uint64_t carried(uint64_t ms) { return ms * COOP_CLOCK_RATE / RATE_DEN; }

// ---- the wire

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v), put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

// The length of a map name that fits and is printable ASCII (the text POS carries), 0 when it is not one.
static size_t map_len(const char *s, size_t cap) {
    size_t n = 0;
    while (n < cap && s[n]) {
        if ((unsigned char)s[n] < 0x20 || (unsigned char)s[n] > 0x7e) return 0;
        n++;
    }
    return n < cap ? n : 0;
}

size_t coop_clock_pack(uint8_t *out, size_t cap, const CoopClockMsg *m) {
    const size_t len = map_len(m->area, sizeof m->area);
    if (!len || len > COOP_POS_TEXT || (m->flags & ~COOP_CLOCK_FLAGS) || m->sec >= COOP_CLOCK_DAY_S || m->day >= COOP_CLOCK_DAYS ||
        cap < COOP_CLOCK_HEAD + len)
        return 0;
    out[0] = COOP_CLOCK_VERSION, out[1] = m->flags;
    put32(out + 2, m->seq), put64(out + 6, m->total), put32(out + 14, m->sec);
    out[18] = m->day, out[19] = (uint8_t)len;
    memcpy(out + COOP_CLOCK_HEAD, m->area, len);
    return COOP_CLOCK_HEAD + len;
}

int coop_clock_parse(const uint8_t *p, size_t n, CoopClockMsg *m) {
    if (n < COOP_CLOCK_HEAD || p[0] != COOP_CLOCK_VERSION || (p[1] & ~COOP_CLOCK_FLAGS)) return 0;
    const size_t len = p[19];
    if (!len || len > COOP_POS_TEXT || n != COOP_CLOCK_HEAD + len || get32(p + 14) >= COOP_CLOCK_DAY_S || p[18] >= COOP_CLOCK_DAYS) return 0;
    for (size_t i = 0; i < len; i++)
        if (p[COOP_CLOCK_HEAD + i] < 0x20 || p[COOP_CLOCK_HEAD + i] > 0x7e) return 0;
    memset(m, 0, sizeof *m);
    m->flags = p[1], m->seq = get32(p + 2), m->total = get64(p + 6), m->sec = get32(p + 14), m->day = p[18];
    memcpy(m->area, p + COOP_CLOCK_HEAD, len);
    return 1;
}

int coop_clock_rule_on(const CoopRules *rules) {
    int on = 0;
    return rules && coop_feature_present(rules, COOP_CLOCK_RULE, &on) && on == 1;
}

// ---- this game's own clock

uint32_t coop_clock_forward(uint32_t sec0, uint32_t day0, uint32_t sec1, uint32_t day1) {
    int64_t v = (int64_t)((day1 + COOP_CLOCK_DAYS - day0) % COOP_CLOCK_DAYS) * COOP_CLOCK_DAY_S + (int64_t)sec1 - (int64_t)sec0;
    if (v < 0) v += (int64_t)COOP_CLOCK_DAYS * COOP_CLOCK_DAY_S;
    return (uint32_t)v;
}

void coop_clock_init(CoopClock *c) { memset(c, 0, sizeof *c); }

void coop_clock_set_enabled(CoopClock *c, int on) {
    on = on != 0;
    if (on == c->on) return;
    const uint32_t seq = c->seq;
    const int self_id = c->self_id, maker_id = c->maker_id;
    memset(c, 0, sizeof *c);
    c->seq = seq, c->on = on, c->self_id = self_id, c->maker_id = maker_id;
}

void coop_clock_room(CoopClock *c, int self_id, int maker_id) {
    c->self_id = self_id >= 0 && self_id <= COOP_MAX_MEMBERS ? self_id : 0;
    c->maker_id = maker_id >= 0 && maker_id <= COOP_MAX_MEMBERS ? maker_id : 0;
}

int coop_clock_running(const CoopClock *c, uint64_t now_ms) {
    return c->running_since && now_ms >= c->running_since && now_ms - c->running_since >= COOP_CLOCK_RUNNING_MS &&
           now_ms - c->last_step_ms <= COOP_CLOCK_STAND_MS;
}

static void set_area(CoopClock *c, const char *area) {
    const size_t n = area ? map_len(area, COOP_POS_TEXT + 1) : 0;
    if (n) memcpy(c->area, area, n);
    c->area[n] = 0;
}

void coop_clock_look(CoopClock *c, const CoopClockLook *l) {
    if (!c->on) return;
    const uint64_t now = l->now_ms;
    c->now_ms = now;
    c->event = l->event != 0;
    set_area(c, l->area);
    if (!l->valid || !l->playing || l->sec >= COOP_CLOCK_DAY_S || l->day >= COOP_CLOCK_DAYS) {
        // a load, a change of map, a pause or an unreadable clock: the next reading starts again, and a set under way is
        // neither a success nor a failure (nothing says whether it took)
        c->playing = 0, c->have = 0, c->running_since = 0, c->pending = 0, c->jumped = 0;
        return;
    }
    if (!c->playing) {
        c->playing = 1, c->have = 0, c->running_since = 0, c->jumped = 0;
        c->quiet_until = now + COOP_CLOCK_QUIET_LOAD_MS;
        c->stopped = 0;   // a new save may run its clock (the one that stood: reports/SharedClock.md, E1)
    }
    c->sec = l->sec, c->day = l->day;
    if (!c->have) {
        c->have = 1, c->last_sec = l->sec, c->last_day = l->day;
        return;
    }
    const uint32_t step = coop_clock_forward(c->last_sec, c->last_day, l->sec, l->day);
    c->last_sec = l->sec, c->last_day = l->day;
    if (c->pending) {
        // A set was asked: it took when the clock moved by what was asked beyond what it would have run anyway.
        const uint32_t moved = coop_clock_forward(c->pending_sec, c->pending_day, l->sec, l->day);
        const uint64_t flow = carried(now - c->pending_ms);
        if (moved >= flow + c->pending_fwd / 2) {
            // adopted, never added: the member's total carried on to now (never below this game's own: a join set may be to a member whose total is within the five seconds below)
            const uint64_t adopted = add_sat(c->pending_total, carried(now - c->pending_ms));
            if (adopted > c->total) c->total = adopted;
            c->pending = 0, c->st.sets++;
            c->quiet_set_until = now + COOP_CLOCK_QUIET_SET_MS;
            c->last_step_ms = now;
            if (!c->running_since) c->running_since = now;
        } else if (now - c->pending_ms > COOP_CLOCK_VERIFY_MS) {
            c->pending = 0, c->stopped = 1, c->st.failed++;   // not tried again until the next load
        } else if (step && step <= COOP_CLOCK_THRESHOLD_S) {
            c->last_step_ms = now;   // still running on, nothing added: the total is the member's when the set takes
        }
        return;
    }
    if (!step) {
        if (c->running_since && now - c->last_step_ms > COOP_CLOCK_STAND_MS) c->running_since = 0;   // the clock stands
        return;
    }
    if (step > COOP_CLOCK_JUMP_MAX_S) {
        c->st.local_refused++;   // not a clock that moves: never added
        return;
    }
    c->total = add_sat(c->total, step);
    if (!c->running_since || now - c->last_step_ms > COOP_CLOCK_STAND_MS) c->running_since = now;
    c->last_step_ms = now;
    if (step > COOP_CLOCK_THRESHOLD_S) c->jumped = 1, c->st.jumps++;
}

// ---- sending

size_t coop_clock_outgoing(CoopClock *c, uint64_t now, uint8_t *out, size_t cap) {
    if (!c->on || !c->playing || !c->have || c->pending || !c->area[0] || now < c->quiet_until || now < c->quiet_set_until) return 0;
    const uint8_t flags = (uint8_t)((coop_clock_running(c, now) ? COOP_CLOCK_RUNNING : 0) | (c->event ? COOP_CLOCK_EVENT : 0));
    const int changed = !c->sent_any || flags != c->sent_flags || strcmp(c->area, c->sent_area) || c->jumped;
    const uint64_t since = now >= c->sent_ms ? now - c->sent_ms : COOP_CLOCK_SEND_MS;
    if (c->sent_any && since < COOP_CLOCK_SEND_GAP_MS) return 0;
    if (c->sent_any && !changed && since < COOP_CLOCK_SEND_MS) return 0;
    CoopClockMsg m = {.flags = flags, .seq = c->seq + 1 ? c->seq + 1 : 1, .total = c->total, .sec = c->sec, .day = (uint8_t)c->day};
    memcpy(m.area, c->area, sizeof m.area);
    const size_t n = coop_clock_pack(out, cap, &m);
    if (!n) return 0;
    c->seq = m.seq, c->sent_any = 1, c->sent_ms = now, c->sent_flags = flags, c->jumped = 0;
    memcpy(c->sent_area, c->area, sizeof c->sent_area);
    return n;
}

// ---- receiving

// The total this game could say the room is at, from what it knows of everyone but one member: its own, and the others' carried on.
static uint64_t known_max(const CoopClock *c, int except, uint64_t now) {
    uint64_t top = c->total;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        const CoopClockPeer *p = &c->peer[id];
        if (id == except || !p->any || now < p->recv_ms || now - p->recv_ms > COOP_CLOCK_FRESH_MS) continue;
        const uint64_t t = add_sat(p->total, carried(now - p->recv_ms));
        if (t > top) top = t;
    }
    return top;
}

int coop_clock_receive(CoopClock *c, int from, uint64_t session, uint64_t now, const uint8_t *bytes, size_t n) {
    if (!c->on) return COOP_CLOCK_OFF;
    CoopClockMsg m;
    if (from < 1 || from > COOP_MAX_MEMBERS || !session || !coop_clock_parse(bytes, n, &m)) return c->st.bad++, COOP_CLOCK_BAD;
    CoopClockPeer *p = &c->peer[from];
    const int fresh = coop_pos_fresh(&p->seen, session, m.seq, now);
    if (!fresh) return c->st.replayed++, COOP_CLOCK_REPLAY;
    if (fresh == 2) p->any = 0;   // another session, or a silence of COOP_POS_QUIET_MS: what was kept of the member is not a baseline any more
    int plausible = 1;
    uint8_t advanced = 0;
    uint64_t grew = p->grew_ms;
    if (p->any) {
        const uint64_t elapsed = now >= p->recv_ms ? now - p->recv_ms : 0;
        if (m.total > p->total) {
            const uint64_t growth = m.total - p->total;
            // more than its own clock ran and a song or a bed adds, and above everything this game knows: no clock did that
            if (growth > add_sat(carried(elapsed + COOP_CLOCK_SLACK_MS), COOP_CLOCK_JUMP_MAX_S) &&
                m.total > add_sat(known_max(c, from, now), COOP_CLOCK_THRESHOLD_S))
                plausible = 0;
            advanced = 1, grew = now;
        } else if (m.total == p->total) {
            advanced = p->advanced && now - p->grew_ms <= COOP_CLOCK_SEND_GAP_MS;
        }
    }
    p->prev_total = p->total, p->prev_recv_ms = p->recv_ms;
    p->any = 1, p->session = session, p->recv_ms = now, p->total = m.total, p->grew_ms = grew;
    p->sec = m.sec, p->day = m.day, p->flags = m.flags, p->advanced = advanced, p->plausible = (uint8_t)plausible;
    memcpy(p->area, m.area, sizeof p->area);
    if (!plausible) return c->st.refused++, COOP_CLOCK_REFUSED;
    c->st.taken++;
    return COOP_CLOCK_TAKEN;
}

// ---- deciding

// Whether member id counts as a leader now: accepted, heard within COOP_CLOCK_FRESH_MS, in this game's map, its clock running and
// moving, in no event, and its last total plausible.
static int counts(const CoopClock *c, int id, uint32_t accepted, uint64_t now) {
    const CoopClockPeer *p = &c->peer[id];
    return p->any && (accepted >> id & 1) && now >= p->recv_ms && now - p->recv_ms <= COOP_CLOCK_FRESH_MS &&
           (p->flags & COOP_CLOCK_RUNNING) && !(p->flags & COOP_CLOCK_EVENT) && p->advanced && p->plausible &&
           c->area[0] && !strcmp(p->area, c->area);
}

// The member that counts with the highest total carried on to now (the lower id among equals), 0 when none.
static int best(const CoopClock *c, uint32_t accepted, uint64_t now, uint64_t *total) {
    int top = 0;
    uint64_t top_total = 0;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if (!counts(c, id, accepted, now)) continue;
        const uint64_t t = add_sat(c->peer[id].total, carried(now - c->peer[id].recv_ms));
        if (!top || t > top_total) top = id, top_total = t;
    }
    *total = top_total;
    return top;
}

// The room's hour at a join: the member (0: this game) with the highest total, totals within COOP_CLOCK_THRESHOLD_S of the highest being
// equal, and among the equal the maker, else the lowest id (this game is self_id, 0 when unknown). Its total, carried on, into total.
static int join_reference(const CoopClock *c, uint32_t accepted, uint64_t now, uint64_t *total) {
    uint64_t top = c->total, t[COOP_MAX_MEMBERS + 1] = {c->total};
    int in[COOP_MAX_MEMBERS + 1] = {1};
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
        if (!counts(c, id, accepted, now)) continue;
        in[id] = 1, t[id] = add_sat(c->peer[id].total, carried(now - c->peer[id].recv_ms));
        if (t[id] > top) top = t[id];
    }
    int pick = -1, pick_who = 0;
    for (int id = 0; id <= COOP_MAX_MEMBERS; id++) {
        if (!in[id] || t[id] + COOP_CLOCK_THRESHOLD_S < top) continue;
        const int who = id == 0 ? c->self_id : id;
        const int maker = c->maker_id && who == c->maker_id;
        const int pick_maker = pick >= 0 && c->maker_id && pick_who == c->maker_id;
        if (pick < 0 || (maker && !pick_maker) || (!maker && !pick_maker && who < pick_who)) pick = id, pick_who = who;
    }
    *total = t[pick];
    return pick;
}

int coop_clock_leader(const CoopClock *c, uint64_t now, uint32_t accepted, uint64_t *ahead) {
    uint64_t total = 0;
    const int id = c->on ? best(c, accepted, now, &total) : 0;
    if (ahead) *ahead = id && total > c->total ? total - c->total : 0;
    return id;
}

int coop_clock_poll(CoopClock *c, uint64_t now, uint32_t accepted, CoopClockSet *set) {
    if (!c->on) return 0;
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
        if (!(accepted >> id & 1)) c->peer[id].any = 0;
    if (!c->playing || !c->have || c->event || c->stopped || c->pending || !c->area[0] || !coop_clock_running(c, now) ||
        now < c->quiet_until || now < c->quiet_set_until || (c->issued_once && now - c->last_issue_ms < COOP_CLOCK_SET_EVERY_MS))
        return 0;
    uint64_t total = 0;
    int id = best(c, accepted, now, &total);
    if (!c->joined) {
        if (!id) return 0;                                        // nobody to meet yet: the join waits for the first member that counts
        c->joined = 1;                                            // decided once, whatever it comes to
        id = join_reference(c, accepted, now, &total);
        if (!id) return 0;                                        // this game is the room's hour
    } else if (!id || total <= c->total || total - c->total <= COOP_CLOCK_THRESHOLD_S) {
        return 0;
    }
    const CoopClockPeer *p = &c->peer[id];
    const uint32_t target = (uint32_t)((p->sec + carried(now - p->recv_ms)) % COOP_CLOCK_DAY_S);
    const uint32_t forward = (target + COOP_CLOCK_DAY_S - c->sec) % COOP_CLOCK_DAY_S;
    if (forward <= COOP_CLOCK_THRESHOLD_S || forward >= COOP_CLOCK_DAY_S - COOP_CLOCK_THRESHOLD_S) {
        if (total > c->total) c->total = total;
        c->st.aligned++;   // the same sky already: the total is taken without a set
        return 0;
    }
    set->sec = target, set->member = id, set->session = p->session, set->total = total;
    set->from_sec = c->sec, set->from_day = c->day, set->forward = forward;
    return 1;
}

void coop_clock_issued(CoopClock *c, uint64_t now, const CoopClockSet *set) {
    if (!c->on) return;
    c->pending = 1, c->pending_ms = now, c->pending_total = set->total;
    c->pending_sec = set->from_sec, c->pending_day = set->from_day, c->pending_fwd = set->forward;
    c->issued_once = 1, c->last_issue_ms = now;
}

void coop_clock_denied(CoopClock *c, uint64_t now) {
    if (!c->on) return;
    c->st.denied++, c->issued_once = 1, c->last_issue_ms = now;
}
