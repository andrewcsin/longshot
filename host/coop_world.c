/* (longshot) The shared world's layer: see coop_world.h. Game-free: no allocation, no socket, no lock, no guest memory. */
#include "coop_world.h"

#include <string.h>

/* ---- what the engines send */

static int to_one(const CoopWorld *w, int member, int reliable, const uint8_t *b, size_t n) {
    if (member < 1 || member > COOP_OWNER_MEMBERS || member == w->room.self) return 0;
    if (reliable) return w->sink.event && w->sink.event(w->sink.user, member, b, n);
    return w->sink.datagram && w->sink.datagram(w->sink.user, member, b, n);
}

/* member 0: every accepted member for a datagram (PRESENT says where this game is and is for everyone who may share the world with it),
   the accepted members known to be in `area` for an event (a claim, a break). 1 when at least one was queued, or when there was no one. */
static int to_many(const CoopWorld *w, uint64_t area, int reliable, const uint8_t *b, size_t n) {
    uint32_t who = reliable ? coop_owner_area_members(&w->owner, area) : w->room.accepted;
    int sent = 0, any = 0;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
        if (!(who >> m & 1) || m == w->room.self || !w->room.session[m] || !(w->room.accepted >> m & 1)) continue;
        any = 1;
        if (to_one(w, m, reliable, b, n)) sent = 1;
    }
    return sent || !any;
}

static void owner_send(void *user, int member, int reliable, const uint8_t *b, size_t n) {
    CoopWorld *w = user;
    if (member) to_one(w, member, reliable, b, n);
    else to_many(w, w->room.area, reliable, b, n);
}

static void owner_event(void *user, const CoopOwnerEvent *e) {
    CoopWorld *w = user;
    if (w->sink.owned) w->sink.owned(w->sink.user, e);
}

static int ledger_send(void *user, int member, uint64_t area, int reliable, const uint8_t *b, size_t n) {
    CoopWorld *w = user;
    (void)reliable;   /* (every ledger message is an event: it is a set, a total or a question that must arrive) */
    return member ? to_one(w, member, 1, b, n) : to_many(w, area, 1, b, n);
}

static void ledger_set(void *user, uint64_t area, int kind, CoopObjectId id, uint32_t value) {
    CoopWorld *w = user;
    (void)area, (void)kind, (void)id, (void)value;
    w->stats.breaks_known++;
}

/* ---- start and stop */

void coop_world_init(CoopWorld *w, const CoopWorldSink *sink) {
    memset(w, 0, sizeof *w);
    if (sink) w->sink = *sink;
}

unsigned coop_world_rule_bits(const CoopRules *rules) {
    if (!rules || !rules->epoch || rules->features.count > COOP_FEATURE_MAX) return 0;   /* (read as the hit rule is: no state engine to link) */
    for (unsigned i = 0; i < rules->features.count; i++) {
        const uint8_t *p = rules->features.bytes + 3 * i;
        if (p[0] != COOP_RULE_WORLD) continue;
        const int v = (int16_t)(uint16_t)(p[1] | (unsigned)p[2] << 8);
        return v < 0 ? 0 : (unsigned)v & COOP_WORLD_SUPPORTED;
    }
    return 0;
}

/* Everything forgotten: the same as a world never started. */
static void stop(CoopWorld *w) {
    const CoopWorldSink sink = w->sink;
    const CoopWorldStats stats = w->stats;
    memset(w, 0, sizeof *w);
    w->sink = sink, w->stats = stats;
}

/* The room waits for its acceptance (a member arrived or left): the engines stop, nothing is run, sent, taken or recorded, and the ledger and the list of
   this game's own breaks stay for this member id and this session. Another session (or none) while waiting forgets them. */
static void wait(CoopWorld *w, int self, uint64_t session) {
    if (w->running) {
        memset(&w->owner, 0, sizeof w->owner);
        memset(w->slot, 0, sizeof w->slot);
        w->head = w->count = 0;
        memset(&w->big, 0, sizeof w->big);
        w->big_used = 0;
        memset(w->held, 0, sizeof w->held);
        memset(w->bucket, 0, sizeof w->bucket);
        memset(&w->room, 0, sizeof w->room);
        w->running = 0, w->kept = 1, w->kept_self = self, w->kept_session = session;
    } else if (w->kept && (w->kept_self != self || w->kept_session != session)) {
        stop(w);
    }
}

static void start(CoopWorld *w, int self, uint64_t session) {
    const int keep = w->kept && w->kept_self == self && session && w->kept_session == session;
    if (!keep) stop(w);   /* a world never started, another member id or another session: nothing is known */
    const CoopOwnerSink os = {owner_send, owner_event, w};
    coop_owner_init(&w->owner, self, &os);
    if (!keep) {
        const CoopLedgerSink ls = {ledger_send, ledger_set, NULL, w};
        coop_ledger_init(&w->ledger, self, &ls);
    }
    w->kept = 0, w->running = 1;
}

void coop_world_room(CoopWorld *w, const CoopWorldRoom *r, uint64_t now) {
    const unsigned bits = r ? r->bits & COOP_WORLD_SUPPORTED : 0;
    if (!r || r->self < 1 || r->self > COOP_OWNER_MEMBERS) {
        if (w->running || w->kept) stop(w);
        return;
    }
    const uint64_t session = r->session[r->self];
    if (!bits) {
        if (r->holding && session) wait(w, r->self, session);
        else if (w->running || w->kept) stop(w);
        return;
    }
    if (!w->running || w->room.self != r->self || w->room.session[r->self] != session) start(w, r->self, session);
    w->room = *r, w->room.bits = bits;
    coop_owner_roster(&w->owner, r->session, r->accepted, now);
    coop_ledger_roster(&w->ledger, r->session, r->accepted, now);
    coop_owner_self(&w->owner, r->area, r->status, now);
    coop_ledger_area(&w->ledger, r->area, now);
}

int coop_world_on(const CoopWorld *w, unsigned bit) { return w->running && w->room.area && (w->room.bits & bit) == bit; }

uint32_t coop_world_in_area(const CoopWorld *w) { return w->running && w->room.area ? coop_owner_area_members(&w->owner, w->room.area) : 0; }

unsigned coop_world_players(const CoopWorld *w) {
    if (!w->running || !w->room.area) return 0;
    unsigned n = w->room.status ? 0 : 1;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
        const CoopOwnerMember *x = &w->owner.m[m];
        if (m != w->room.self && x->accepted && x->area == w->room.area && !x->status && w->owner.now - x->seq_at <= COOP_OWNER_LIST_TTL_MS) n++;
    }
    return n;
}

/* ---- what arrives */

static int slot_free(const CoopWorld *w) { return w->count < COOP_WORLD_SLOTS; }

int coop_world_push(CoopWorld *w, int event, int from, uint64_t session, const uint8_t *bytes, size_t n, uint64_t now) {
    if (!w->running) return 0;
    w->stats.pushed++;
    if (from < 1 || from > COOP_OWNER_MEMBERS || from == w->room.self || !session || session != w->room.session[from] ||
        !(w->room.accepted >> from & 1) || !bytes || !n) return w->stats.refused++, 0;
    const int type_l = coop_ledger_type(bytes, n);
    if (!coop_owner_type(bytes, n) && !type_l) return w->stats.refused++, 0;
    if (type_l == COOP_LEDGER_SET) {   /* the one big message: a newcomer's answer. One waits at a time, the newest. */
        if (n > COOP_LEDGER_SET_BYTES) return w->stats.refused++, 0;
        w->big.event = (uint8_t)(event != 0), w->big.from = (uint8_t)from, w->big.n = (uint16_t)n, w->big.session = session, w->big.at_ms = now;
        memcpy(w->big_bytes, bytes, n), w->big_used = 1;
        return 1;
    }
    if (n > COOP_WORLD_SLOT_BYTES) return w->stats.refused++, 0;
    if (!slot_free(w)) return w->stats.lost++, 0;
    CoopWorldSlot *s = &w->slot[(w->head + w->count++) % COOP_WORLD_SLOTS];
    s->event = (uint8_t)(event != 0), s->from = (uint8_t)from, s->n = (uint16_t)n, s->session = session, s->at_ms = now;
    memcpy(s->bytes, bytes, n);
    return 1;
}

enum { DELIVERED, HOLD, DROPPED };

/* The entries a DELTA or DAMAGE would add, for the per-sender allowance; 0 for anything else. */
static unsigned entries_of(int type, const uint8_t *bytes, size_t n, uint64_t *area, int *kind) {
    if (type == COOP_LEDGER_DELTA) {
        CoopLedgerDeltaMsg m;
        if (!coop_ledger_delta_parse(bytes, n, &m)) return 0;
        *area = m.area, *kind = m.kind;
        return m.n;
    }
    if (type == COOP_LEDGER_DAMAGE) {
        CoopLedgerDamageMsg m;
        if (!coop_ledger_damage_parse(bytes, n, &m)) return 0;
        *area = m.area, *kind = 0;
        return m.n;
    }
    return 0;
}

static int allowance(CoopWorld *w, int from, unsigned entries, uint64_t now) {
    CoopWorldBucket *b = &w->bucket[from];
    if (b->session != w->room.session[from]) b->session = w->room.session[from], b->tokens = COOP_WORLD_DELTA_BURST * 1000u, b->at_ms = now;
    if (now > b->at_ms) {
        const uint64_t gain = (now - b->at_ms) * COOP_WORLD_DELTA_PER_S;
        b->tokens = gain >= COOP_WORLD_DELTA_BURST * 1000u ? COOP_WORLD_DELTA_BURST * 1000u : (uint32_t)(b->tokens + gain);
        if (b->tokens > COOP_WORLD_DELTA_BURST * 1000u) b->tokens = COOP_WORLD_DELTA_BURST * 1000u;
        b->at_ms = now;
    }
    if (b->tokens < entries * 1000u) return 0;
    b->tokens -= entries * 1000u;
    return 1;
}

static int deliver(CoopWorld *w, int from, uint64_t session, const uint8_t *bytes, size_t n, uint64_t now, int may_hold) {
    if (session != w->room.session[from] || !(w->room.accepted >> from & 1)) return w->stats.refused++, DROPPED;
    const int type_o = coop_owner_type(bytes, n), type_l = coop_ledger_type(bytes, n);
    if (type_o) {
        w->stats.taken++;
        if (coop_owner_receive(&w->owner, from, bytes, n, now) == COOP_OWNER_REFUSED) w->stats.refused++;
        return DELIVERED;
    }
    if (!type_l) return w->stats.refused++, DROPPED;
    if (type_l == COOP_LEDGER_DELTA || type_l == COOP_LEDGER_DAMAGE) {
        uint64_t area = 0;
        int kind = 0;
        const unsigned entries = entries_of(type_l, bytes, n, &area, &kind);
        if (!entries) return w->stats.refused++, DROPPED;   /* (a parser that fails is a message that is not exact) */
        const unsigned needs = type_l == COOP_LEDGER_DELTA ? (kind == COOP_LEDGER_BREAK ? COOP_WORLD_BREAKABLES : COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES)
                                                           : COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES;
        if (!(w->room.bits & needs)) return w->stats.refused++, DROPPED;   /* the room does not share this kind here */
        if (area != w->room.area) return DROPPED;                          /* an area this game is not in now: nothing to apply and nothing to keep */
        if (!(coop_owner_area_members(&w->owner, w->room.area) >> from & 1)) {   /* the sender has not said it is in this area */
            if (may_hold) return HOLD;
            return w->stats.expired++, DROPPED;
        }
        if (!allowance(w, from, entries, now)) return w->stats.limited++, DROPPED;
    }
    w->stats.taken++;
    if (coop_ledger_receive(&w->ledger, from, bytes, n, now) == COOP_LEDGER_REFUSED) w->stats.refused++;
    return DELIVERED;
}

static void hold(CoopWorld *w, const CoopWorldSlot *s) {
    for (unsigned i = 0; i < COOP_WORLD_WAIT; i++) {
        CoopWorldHeld *h = &w->held[i];
        if (h->used) continue;
        if (s->n > sizeof h->bytes) break;
        h->used = 1, h->from = s->from, h->session = s->session, h->at_ms = s->at_ms, h->n = s->n;
        memcpy(h->bytes, s->bytes, s->n);
        w->stats.waited++;
        return;
    }
    w->stats.lost++;
}

void coop_world_frame(CoopWorld *w, uint64_t now) {
    if (!w->running) return;
    for (unsigned i = 0; i < COOP_WORLD_WAIT; i++) {   /* what waited for its sender's PRESENT */
        CoopWorldHeld *h = &w->held[i];
        if (!h->used) continue;
        if (now - h->at_ms > COOP_WORLD_WAIT_MS) {
            h->used = 0, w->stats.expired++;
            continue;
        }
        if (deliver(w, h->from, h->session, h->bytes, h->n, now, 1) != HOLD) h->used = 0;
    }
    for (unsigned k = 0; k < COOP_WORLD_PER_FRAME && w->count; k++) {
        CoopWorldSlot *s = &w->slot[w->head];
        w->head = (w->head + 1) % COOP_WORLD_SLOTS, w->count--;
        if (deliver(w, s->from, s->session, s->bytes, s->n, now, 1) == HOLD) hold(w, s);
    }
    if (w->big_used) {
        w->big_used = 0;
        deliver(w, w->big.from, w->big.session, w->big_bytes, w->big.n, now, 0);
    }
    coop_owner_tick(&w->owner, now);
    coop_ledger_tick(&w->ledger, now, coop_owner_area_members(&w->owner, w->room.area), coop_owner_area_lead(&w->owner, w->room.area, w->room.self));
}

/* ---- breaks */

static int own_has(const CoopWorld *w, uint64_t area, CoopObjectId id) {
    for (uint32_t i = 0; i < w->own_n; i++)
        if (w->own[i].area == area && w->own[i].id.key == id.key && w->own[i].id.session == id.session) return 1;
    return 0;
}

int coop_world_break(CoopWorld *w, CoopObjectId id, uint64_t now) {
    if (!coop_world_on(w, COOP_WORLD_BREAKABLES) || !coop_ledger_break(&w->ledger, id, now)) return 0;
    if (w->own_n < COOP_WORLD_OWN) w->own_n++;
    else w->stats.own_full++;
    w->own[w->own_next].area = w->room.area, w->own[w->own_next].id = id;
    w->own_next = (w->own_next + 1) % COOP_WORLD_OWN;
    w->stats.breaks_sent++;
    return 1;
}

int coop_world_room_broke(const CoopWorld *w, CoopObjectId id) {
    return coop_world_on(w, COOP_WORLD_BREAKABLES) && coop_ledger_broken(&w->ledger, id) && !own_has(w, w->room.area, id);
}

void coop_world_applied(CoopWorld *w) { w->stats.breaks_applied++; }
