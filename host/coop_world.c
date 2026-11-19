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

/* ---- the owner's batch (bytes) */

static void put8(uint8_t **p, unsigned v) { *(*p)++ = (uint8_t)v; }
static void put32(uint8_t **p, uint32_t v) { for (int i = 0; i < 4; i++) *(*p)++ = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t **p, uint64_t v) { for (int i = 0; i < 8; i++) *(*p)++ = (uint8_t)(v >> (8 * i)); }
typedef struct { const uint8_t *p; size_t n; int bad; } Rd;
static uint8_t rd8(Rd *r) { if (!r->n) { r->bad = 1; return 0; } r->n--; return *r->p++; }
static uint32_t rd32(Rd *r) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (uint32_t)rd8(r) << (8 * i); return v; }
static uint64_t rd64(Rd *r) { uint64_t v = 0; for (int i = 0; i < 8; i++) v |= (uint64_t)rd8(r) << (8 * i); return v; }

static int batch_ok(const CoopWorldBatch *b) {
    if (!b->area || !b->n || b->n > COOP_WORLD_BATCH_MAX) return 0;
    for (unsigned i = 0; i < b->n; i++)
        if (!b->e[i].id.key || !b->e[i].epoch || (b->e[i].flags & ~COOP_OBJ_FLAGS)) return 0;
    return 1;
}

size_t coop_world_batch_pack(uint8_t *out, size_t cap, const CoopWorldBatch *b) {
    if (!out || !b || !batch_ok(b)) return 0;
    const size_t need = COOP_WORLD_BATCH_HEAD + (size_t)COOP_WORLD_BATCH_ENTRY * b->n;
    if (cap < need) return 0;
    uint8_t *p = out;
    put8(&p, COOP_WORLD_VERSION), put8(&p, COOP_WORLD_BATCH), put64(&p, b->area), put8(&p, b->n);
    for (unsigned i = 0; i < b->n; i++) put64(&p, b->e[i].id.session), put64(&p, b->e[i].id.key), put32(&p, b->e[i].epoch), put8(&p, b->e[i].flags);
    return (size_t)(p - out);
}

int coop_world_batch_parse(const uint8_t *bytes, size_t n, CoopWorldBatch *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopWorldBatch b;
    memset(&b, 0, sizeof b);
    if (rd8(&r) != COOP_WORLD_VERSION || rd8(&r) != COOP_WORLD_BATCH) return 0;
    b.area = rd64(&r), b.n = rd8(&r);
    if (b.n > COOP_WORLD_BATCH_MAX) return 0;
    for (unsigned i = 0; i < b.n; i++) b.e[i].id.session = rd64(&r), b.e[i].id.key = rd64(&r), b.e[i].epoch = rd32(&r), b.e[i].flags = rd8(&r);
    if (r.bad || r.n || !batch_ok(&b)) return 0;
    *out = b;
    return 1;
}

static int batch_type(const uint8_t *bytes, size_t n) { return bytes && n >= 2 && bytes[0] == COOP_WORLD_VERSION && bytes[1] == COOP_WORLD_BATCH; }

/* ---- the enemies this game lists (the functions that make them are below) */

static CoopWorldEnemy *enemy_find(const CoopWorld *w, CoopObjectId id) {
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) {
        const CoopWorldEnemy *e = &w->enemy[i];
        if (e->used && e->id.key == id.key && e->id.session == id.session) return (CoopWorldEnemy *)e;
    }
    return NULL;
}

/* The room shares enemies of one class or of both: the machinery (listing, totals, kills, batches, hand-overs) runs for either bit; a listing needs its own class's bit. */
static int enemies_on(const CoopWorld *w) { return coop_world_on(w, COOP_WORLD_ENEMIES) || coop_world_on(w, COOP_WORLD_BOSSES); }

/* a kill of the life this entry is of is recorded: that life is over */
static int enemy_killed(const CoopWorld *w, const CoopWorldEnemy *e) { return coop_ledger_killed(&w->ledger, e->id) >= e->gen; }

/* The owner engine's events run inside its calls, which must not be entered again: an ask waits here for the end of the frame (the same ask is one),
   and a hand-over's state goes into the ledger (a different engine). */
static void ask_queue(CoopWorld *w, CoopObjectId id, int member) {
    for (unsigned i = 0; i < w->asks; i++)
        if (w->ask[i].member == member && w->ask[i].id.key == id.key && w->ask[i].id.session == id.session) return;
    if (w->asks >= COOP_WORLD_ASKS) {
        w->stats.asks_lost++;   /* (the asker replaces an owner that does not answer within COOP_OWNER_ASK_MS) */
        return;
    }
    w->ask[w->asks].id = id, w->ask[w->asks].member = member, w->asks++;
}

/* a percentage a life may have: 100 at least, its class's cap at most */
static int pct_ok(const CoopWorldEnemy *e, unsigned pct) { return pct >= 100 && pct <= (unsigned)(e->boss ? COOP_WORLD_BOSS_PCT_MAX : COOP_WORLD_LIFE_PCT_MAX); }
static void adopt_pct(CoopWorld *w, CoopWorldEnemy *e, uint32_t gen, unsigned pct);   /* (below) */

/* A hand-over to this game: the old owner's state is every player's total of this enemy and the life's percentage (a SEED). Only a state that names this enemy in
   this area, with a percentage its class allows, is taken. */
static void take_state(CoopWorld *w, const CoopOwnerEvent *e) {
    if (e->state_n) {
        CoopLedgerSeedMsg m;
        CoopWorldEnemy *x = enemy_find(w, e->id);
        if (!coop_ledger_seed_msg_parse(e->state, e->state_n, &m) || m.area != e->area || m.id.key != e->id.key || m.id.session != e->id.session || (x && !pct_ok(x, m.pct))) {
            w->stats.refused++;
            return;
        }
        coop_ledger_seed_take(&w->ledger, e->state, e->state_n, NULL, w->owner.now);
        if (x) adopt_pct(w, x, m.gen, m.pct);
    }
    w->stats.handovers_taken++;
}

static void owner_event(void *user, const CoopOwnerEvent *e) {
    CoopWorld *w = user;
    if (enemies_on(w)) {
        if (e->type == COOP_OWNER_EV_ASKED) ask_queue(w, e->id, e->member);
        else if (e->type == COOP_OWNER_EV_GAINED && e->state) take_state(w, e);   /* (a state only comes with a hand-over) */
    }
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

/* The owner engine's list counter (PRESENT) belongs to this member's session on the wire: a peer takes a list only above the last one it took from the session, and ignores the
   others as replays until COOP_OWNER_QUIET_MS (6 s) have passed since the last one it took, keeping that member's last area, status and listings meanwhile (so it counts the
   member out of the area, or still paused, and starts a life of the Baba at the wrong count: the d12 Baba hold). An engine that is dropped (a wait, a stop) and made again for the
   same member id in the same session must therefore go on from its counter, not start at 1 again: the counter of a running engine is kept, with the member id and the session it
   belongs to, whenever the engine is dropped, and survives stop() as the sink and the statistics do. Another member id or session starts at 0, as the peers start it again then
   (coop_owner_roster). A world that is not running has no engine to read: what the last one left stays. */
static void note_seq(CoopWorld *w) {
    if (!w->running) return;
    w->present_seq.self = w->room.self, w->present_seq.session = w->room.session[w->room.self], w->present_seq.last = w->owner.seq;
}

/* Everything forgotten: the same as a world never started (but for the list counter, above). */
static void stop(CoopWorld *w) {
    note_seq(w);
    const CoopWorldSink sink = w->sink;
    const CoopWorldStats stats = w->stats;
    const CoopWorldPresentSeq seq = w->present_seq;
    memset(w, 0, sizeof *w);
    w->sink = sink, w->stats = stats, w->present_seq = seq;
}

/* The room waits for its acceptance (a member arrived or left): the engines stop, nothing is run, sent, taken or recorded, and the ledger and the list of
   this game's own breaks and kills stay for this member id and this session, with what a life needs of the enemies (its percentage, that it is dead).
   What was only listed, and the questions waiting for an answer, are dropped: the next walk lists again. Another session (or none) while waiting forgets
   them. A member that arrives changes the count of players, and a life that started with another count must keep its percentage: that is why a started
   life is kept. The engine's list counter is kept too (note_seq): the game that runs again is the same member in the same session, whose lists the peers must take at once.
   So is where each member was and when this game took its list (recall): the engine made again knows nobody's area, so its first claim and its owner's batch would reach no one until
   each member's next list, up to COOP_OWNER_PRESENT_MS later, and the peers would count that silence against an owner that waited a few seconds (coop_owner_recall, COOP_OWNER_SILENT_MS). */
static void wait(CoopWorld *w, int self, uint64_t session) {
    if (w->running) {
        note_seq(w);
        for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) {
            CoopWorldEnemy *e = &w->enemy[i];
            if (!e->used || enemy_killed(w, e)) continue;
            if (e->started || e->ready) e->gone = 1;   /* (a boss that is ready is kept as well: a wait is not a new visit) */
            else memset(e, 0, sizeof *e);
        }
        memset(w->recall, 0, sizeof w->recall);   /* where each member was, as far as this game knew: the engine made again starts with that, not with nobody (coop_owner_recall) */
        for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
            const CoopOwnerMember *x = &w->owner.m[m];
            if (m != w->room.self && x->accepted && x->area) w->recall[m].session = x->session, w->recall[m].area = x->area, w->recall[m].seq_at = x->seq_at;
        }
        w->recalls = 1;
        memset(w->ask, 0, sizeof w->ask);
        w->asks = 0;
        memset(&w->owner, 0, sizeof w->owner);
        memset(w->slot, 0, sizeof w->slot);
        w->head = w->count = 0;
        memset(&w->big, 0, sizeof w->big);
        w->big_used = 0;
        memset(w->held, 0, sizeof w->held);
        memset(w->bucket, 0, sizeof w->bucket);
        w->kept_area = w->room.area, w->kept_to = 0, w->status_said = 0, w->status_ms = 0;
        for (int m = 1; m <= COOP_OWNER_MEMBERS; m++)
            if (m != w->room.self && w->room.session[m] && (w->room.accepted >> m & 1)) w->kept_to |= 1u << m;
        memset(&w->room, 0, sizeof w->room);
        w->in_seen = 0;
        w->running = 0, w->kept = 1, w->kept_self = self, w->kept_session = session;
    } else if (w->kept && (w->kept_self != self || w->kept_session != session)) {
        stop(w);
    }
}

int coop_world_status(CoopWorld *w, unsigned status, uint64_t now) {
    if (w->running || !status || status == w->status_said) return 0;   /* (a game that never waited has no area kept, and the pack refuses it, as it does bits that are no status) */
    if (w->status_said && now - w->status_ms < COOP_WORLD_STATUS_MS) return 0;
    uint8_t buf[COOP_OWNER_PRESENT_HEAD];
    const CoopOwnerPresent p = {.seq = w->present_seq.last + 1, .area = w->kept_area, .status = (uint8_t)status};
    const size_t n = coop_owner_present_pack(buf, sizeof buf, &p);
    if (!n || !w->sink.datagram) return 0;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++)
        if (w->kept_to >> m & 1) w->sink.datagram(w->sink.user, m, buf, n);
    w->present_seq.last = p.seq, w->status_said = status, w->status_ms = now;
    return 1;
}

static void start(CoopWorld *w, int self, uint64_t session) {
    const int keep = w->kept && w->kept_self == self && session && w->kept_session == session;
    if (!keep) stop(w);   /* a world never started, another member id or another session: nothing is known */
    const CoopOwnerSink os = {owner_send, owner_event, w};
    coop_owner_init(&w->owner, self, &os);
    if (session && w->present_seq.session == session && w->present_seq.self == self) coop_owner_resume(&w->owner, w->present_seq.last);   /* (the same member in the same session) */
    if (!keep) {
        const CoopLedgerSink ls = {ledger_send, ledger_set, NULL, w};
        coop_ledger_init(&w->ledger, self, &ls);
    }
    w->kept = 0, w->running = 1;
}

/* This game no longer lists them (another area, or the room no longer shares their class): the owner engine is told, unless it drops them itself. `lost`: the
   room bits (COOP_WORLD_ENEMIES, COOP_WORLD_BOSSES) of the classes that go. The questions waiting for an answer go with them. */
static void enemies_drop(CoopWorld *w, int unlist, unsigned lost, uint64_t now) {
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) {
        CoopWorldEnemy *e = &w->enemy[i];
        if (!e->used || !(lost & (e->boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES))) continue;
        if (unlist) coop_owner_unlist(&w->owner, e->id, now);
        memset(e, 0, sizeof *e);
    }
    memset(w->ask, 0, sizeof w->ask);
    w->asks = 0;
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
    const int same = w->running && w->room.self == r->self && w->room.session[r->self] == session;
    if (!same) start(w, r->self, session);
    if (w->ledger.area != r->area) enemies_drop(w, 0, COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES, now);   /* another area (also after a wait): what was listed in the one left is gone, its kills are not */
    else if (same && (w->room.bits & ~bits & (COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES))) enemies_drop(w, 1, w->room.bits & ~bits, now);   /* the room stops sharing a class */
    w->room = *r, w->room.bits = bits;
    coop_owner_roster(&w->owner, r->session, r->accepted, now);
    if (w->recalls) {   /* the engine made again after a wait: it knows the members' areas as the last one did, so its first claim and batch reach them */
        for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) coop_owner_recall(&w->owner, m, w->recall[m].session, w->recall[m].area, w->recall[m].seq_at, now);
        memset(w->recall, 0, sizeof w->recall), w->recalls = 0;
    }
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
        /* (a member that went quiet still counts for COOP_WORLD_COUNT_GRACE_MS: a stalled game must not make the count of the others fall; one that left, changed area or says it is not fit does not) */
        if (m != w->room.self && x->accepted && x->area == w->room.area && !x->status && w->owner.now - x->seq_at <= COOP_WORLD_COUNT_GRACE_MS) n++;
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
    if (!coop_owner_type(bytes, n) && !type_l && !batch_type(bytes, n)) return w->stats.refused++, 0;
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

/* The kill entries of a DELTA that this game can believe now: out is the same message with only those (0 when none). A kill ends a life, and the
   room's key is shared, so a kill counts only for an enemy this game lists, of the life that is alive here or an earlier one, and either from the member
   this game knows as its owner or when the totals already reach its life. A kill that is neither is counted (kills_unproven) and not kept; the ledgers'
   periodic comparison brings a kill that was true but arrived before its proof. */
static size_t proven_kills(CoopWorld *w, int from, const uint8_t *bytes, size_t n, uint8_t *out, size_t cap) {
    CoopLedgerDeltaMsg m, ok;
    if (!coop_ledger_delta_parse(bytes, n, &m)) return 0;
    memset(&ok, 0, sizeof ok);
    ok.area = m.area, ok.kind = m.kind;
    for (unsigned i = 0; i < m.n; i++) {
        const CoopWorldEnemy *e = enemy_find(w, m.e[i].id);
        const int proven = e && m.e[i].value <= e->gen &&
                           (enemy_killed(w, e) || coop_owner_owner(&w->owner, e->id, NULL) == from || coop_ledger_total(&w->ledger, e->id) >= e->base);
        if (proven) ok.e[ok.n++] = m.e[i];
        else w->stats.kills_unproven++;
    }
    return ok.n ? coop_ledger_delta_pack(out, cap, &ok) : 0;
}

/* The RESET entries of a DELTA that this game can believe now (a RESET ends the life of a boss without a death, so it heals: the sender says no ready member lists
   it, and this game checks that with what it knows): only for an enemy this game lists, of the life it has or an earlier one, that no fit member lists ready (this
   game included: a ready boss and an ordinary enemy are listed ready, so a RESET is believed for a boss only unready copies list). Any other is counted (resets_unproven) and not kept; a game that does not list the boss gets the abandoned generation
   from the comparison of the sets (every 5 s, one member in turn). */
static size_t proven_resets(CoopWorld *w, const uint8_t *bytes, size_t n, uint8_t *out, size_t cap) {
    CoopLedgerDeltaMsg m, ok;
    if (!coop_ledger_delta_parse(bytes, n, &m)) return 0;
    memset(&ok, 0, sizeof ok);
    ok.area = m.area, ok.kind = m.kind;
    for (unsigned i = 0; i < m.n; i++) {
        const CoopWorldEnemy *e = enemy_find(w, m.e[i].id);
        const int proven = e && !e->gone && m.e[i].value <= e->gen &&
                           !coop_owner_ready_listers(&w->owner, e->id);
        if (proven) ok.e[ok.n++] = m.e[i];
        else w->stats.resets_unproven++;
    }
    return ok.n ? coop_ledger_delta_pack(out, cap, &ok) : 0;
}

/* A SEED: the owner of an enemy this game lists tells it every player's total of the life and the life's percentage. Taken only from the member this game knows as the
   owner of an enemy it lists (until the owner's claim has reached this game it waits, like a total from a member whose list has not: COOP_WORLD_WAIT_MS), of the
   life it has, with a percentage its class allows; the totals merge by the highest and the percentage becomes this game's for the life. */
static int deliver_seed(CoopWorld *w, int from, const uint8_t *bytes, size_t n, uint64_t now, int may_hold) {
    CoopLedgerSeedMsg m;
    if (!enemies_on(w) || !coop_ledger_seed_msg_parse(bytes, n, &m)) return w->stats.refused++, DROPPED;
    if (m.area != w->room.area) return DROPPED;
    if (!(coop_owner_area_members(&w->owner, w->room.area) >> from & 1)) {   /* the sender has not said it is in this area */
        if (may_hold) return HOLD;
        return w->stats.expired++, DROPPED;
    }
    CoopWorldEnemy *e = enemy_find(w, m.id);
    if (!e || e->gone || enemy_killed(w, e)) return DROPPED;   /* nothing to apply: this game does not list it, or its life is over */
    const int owner = coop_owner_owner(&w->owner, e->id, NULL);
    if (owner != from) {
        if (!owner && may_hold) return HOLD;
        return w->stats.seeds_unproven++, DROPPED;
    }
    if (!pct_ok(e, m.pct)) return w->stats.refused++, DROPPED;
    if (!allowance(w, from, m.n, now)) return w->stats.limited++, DROPPED;
    w->stats.taken++;
    coop_ledger_seed_take(&w->ledger, bytes, n, NULL, now);
    adopt_pct(w, e, m.gen, m.pct);
    w->stats.seeds_taken++;
    return DELIVERED;
}

static int deliver(CoopWorld *w, int from, uint64_t session, const uint8_t *bytes, size_t n, uint64_t now, int may_hold) {
    uint8_t proven[COOP_LEDGER_DELTA_HEAD + 20 * COOP_LEDGER_DAMAGE_MAX];
    if (session != w->room.session[from] || !(w->room.accepted >> from & 1)) return w->stats.refused++, DROPPED;
    const int type_o = coop_owner_type(bytes, n), type_l = coop_ledger_type(bytes, n);
    if (type_o) {
        w->stats.taken++;
        if (coop_owner_receive(&w->owner, from, bytes, n, now) == COOP_OWNER_REFUSED) w->stats.refused++;
        return DELIVERED;
    }
    if (batch_type(bytes, n)) {   /* the owner names what it owns: each is a sample of that owner's claim, which also tells the engine the owner is alive */
        CoopWorldBatch m;
        if (!(w->room.bits & (COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES)) || !coop_world_batch_parse(bytes, n, &m)) return w->stats.refused++, DROPPED;
        int refused = 0;
        w->stats.taken++;
        for (unsigned i = 0; i < m.n; i++)
            refused |= coop_owner_sample(&w->owner, from, m.area, m.e[i].id, m.e[i].epoch, m.e[i].flags, now) == COOP_OWNER_REFUSED;
        if (refused) w->stats.refused++;
        return DELIVERED;
    }
    if (!type_l) return w->stats.refused++, DROPPED;
    if (type_l == COOP_LEDGER_SEED) return deliver_seed(w, from, bytes, n, now, may_hold);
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
        if (type_l == COOP_LEDGER_DELTA && kind == COOP_LEDGER_KILL) {   /* (a break needs no proof: it is one-way and ends nothing) */
            n = proven_kills(w, from, bytes, n, proven, sizeof proven), bytes = proven;
            if (!n) return DROPPED;
        } else if (type_l == COOP_LEDGER_DELTA && kind == COOP_LEDGER_RESET) {
            n = proven_resets(w, bytes, n, proven, sizeof proven), bytes = proven;
            if (!n) return DROPPED;
        }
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

/* What this game owns, named to the members in its area every COOP_WORLD_BATCH_MS (a datagram: the next one says it again). */
static void batch_send(CoopWorld *w, uint64_t now) {
    if (!enemies_on(w) || (w->batch_ms && now - w->batch_ms < COOP_WORLD_BATCH_MS)) return;
    w->batch_ms = now;
    const uint32_t who = coop_owner_area_members(&w->owner, w->room.area);
    CoopWorldBatch m;
    memset(&m, 0, sizeof m);
    m.area = w->room.area;
    for (unsigned i = 0;; i++) {
        const int last = i >= COOP_OWNER_OBJECTS;
        if (!last) {
            const CoopOwnerObject *o = &w->owner.o[i];
            if (o->used && o->owner == w->room.self && o->area == w->room.area)
                m.e[m.n].id = o->id, m.e[m.n].epoch = o->epoch, m.e[m.n].flags = o->flags[w->room.self] & COOP_OBJ_FLAGS, m.n++;
        }
        if (m.n == COOP_WORLD_BATCH_MAX || (last && m.n)) {
            uint8_t buf[COOP_WORLD_BATCH_HEAD + COOP_WORLD_BATCH_ENTRY * COOP_WORLD_BATCH_MAX];
            const size_t len = coop_world_batch_pack(buf, sizeof buf, &m);
            for (int to = 1; to <= COOP_OWNER_MEMBERS; to++)
                if (len && (who >> to & 1)) to_one(w, to, 0, buf, len);
            m.n = 0;
        }
        if (last) break;
    }
}

static void answer_asks(CoopWorld *w, uint64_t now);
static void enemies_frame(CoopWorld *w, uint64_t now);
static void seeds_frame(CoopWorld *w);

/* A member that enters this game's area (or is heard again after this game waited) was not told the totals sent before it came, and the ledger sends a
   changed total once: this game's own total of each enemy it has damaged goes out again, to everyone in the area (a total merges by the highest). */
static void totals_for_newcomers(CoopWorld *w) {
    const uint32_t in = coop_owner_area_members(&w->owner, w->room.area);
    if (enemies_on(w) && (in & ~w->in_seen))
        for (unsigned i = 0; i < COOP_LEDGER_OBJECTS; i++)
            if (w->ledger.d[i].used && w->ledger.d[i].area == w->room.area) w->ledger.d[i].sent_total = 0, w->ledger.d[i].sent_ms = 0;
    w->in_seen = in;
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
    totals_for_newcomers(w);
    coop_ledger_tick(&w->ledger, now, coop_owner_area_members(&w->owner, w->room.area), coop_owner_area_lead(&w->owner, w->room.area, w->room.self));
    batch_send(w, now);
    answer_asks(w, now);
    enemies_frame(w, now);
    seeds_frame(w);
}

/* ---- breaks */

static int own_has(const CoopWorld *w, uint64_t area, CoopObjectId id, int kill, uint32_t gen) {
    for (uint32_t i = 0; i < w->own_n; i++) {
        const CoopWorldOwn *o = &w->own[i];
        if (o->area == area && o->id.key == id.key && o->id.session == id.session && o->kill == kill && o->gen == gen) return 1;
    }
    return 0;
}

static void own_put(CoopWorld *w, CoopObjectId id, int kill, uint32_t gen) {
    if (w->own_n < COOP_WORLD_OWN) w->own_n++;
    else w->stats.own_full++;
    CoopWorldOwn *o = &w->own[w->own_next];
    o->area = w->room.area, o->id = id, o->kill = (uint8_t)kill, o->gen = gen;
    w->own_next = (w->own_next + 1) % COOP_WORLD_OWN;
}

int coop_world_break(CoopWorld *w, CoopObjectId id, uint64_t now) {
    if (!coop_world_on(w, COOP_WORLD_BREAKABLES) || !coop_ledger_break(&w->ledger, id, now)) return 0;
    own_put(w, id, 0, 0);
    w->stats.breaks_sent++;
    return 1;
}

int coop_world_room_broke(const CoopWorld *w, CoopObjectId id) {
    return coop_world_on(w, COOP_WORLD_BREAKABLES) && coop_ledger_broken(&w->ledger, id) && !own_has(w, w->room.area, id, 0, 0);
}

void coop_world_applied(CoopWorld *w) { w->stats.breaks_applied++; }

/* ---- enemies */

unsigned coop_world_life_pct(unsigned difficulty, unsigned players) {
    if (difficulty != COOP_DIFFICULTY_AUTO || players <= 1) return 100;
    const uint64_t pct = 100u + (uint64_t)COOP_WORLD_LIFE_PER_PLAYER_PCT * (players - 1u);
    return pct > COOP_WORLD_LIFE_PCT_MAX ? COOP_WORLD_LIFE_PCT_MAX : (unsigned)pct;
}

uint32_t coop_world_scaled_damage(uint32_t damage, unsigned pct) {
    if (!damage) return 0;
    const uint64_t v = (uint64_t)damage * COOP_WORLD_LIFE_UNIT * 100u / (pct ? pct : 100u);
    return v < 1 ? 1 : v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
}

unsigned coop_world_boss_pct(unsigned difficulty, unsigned listers) {
    if (difficulty != COOP_DIFFICULTY_AUTO || listers <= 1) return 100;
    const uint64_t pct = 100u + (uint64_t)COOP_WORLD_BOSS_PCT_PER_PLAYER * (listers - 1u);
    return pct > COOP_WORLD_BOSS_PCT_MAX ? COOP_WORLD_BOSS_PCT_MAX : (unsigned)pct;
}

uint32_t coop_world_scaled_damage_carry(uint32_t damage, unsigned pct, uint32_t carry, uint32_t *carry_out) {
    if (!pct) pct = 100;
    if (carry >= pct) carry = 0;
    uint32_t rest = carry, units = 0;
    if (damage) {
        const uint64_t num = (uint64_t)damage * COOP_WORLD_LIFE_UNIT * 100u + carry;
        const uint64_t v = num / pct;
        units = v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
        rest = v > UINT32_MAX ? 0 : (uint32_t)(num % pct);
    }
    if (carry_out) *carry_out = rest;
    return units;
}

unsigned coop_world_difficulty(const CoopRules *rules) {
    if (!rules || !rules->epoch || rules->features.count > COOP_FEATURE_MAX) return COOP_DIFFICULTY_OFF;   /* (read as rule_bits is) */
    for (unsigned i = 0; i < rules->features.count; i++) {
        const uint8_t *p = rules->features.bytes + 3 * i;
        if (p[0] != COOP_RULE_DIFFICULTY) continue;
        const int v = (int16_t)(uint16_t)(p[1] | (unsigned)p[2] << 8);
        return v == COOP_DIFFICULTY_AUTO ? COOP_DIFFICULTY_AUTO : COOP_DIFFICULTY_OFF;
    }
    return COOP_DIFFICULTY_OFF;
}

static unsigned popcount(uint32_t v) {
    unsigned n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

unsigned coop_world_damage_pct(unsigned rule_on, unsigned members, int boss) {
    if (!rule_on || members <= 1) return 100;
    const uint64_t pct = 100u + (uint64_t)COOP_WORLD_DAMAGE_PER_PLAYER_PCT * (members - 1u);
    const unsigned max = boss ? COOP_WORLD_BOSS_DAMAGE_PCT_MAX : COOP_WORLD_DAMAGE_PCT_MAX;
    return pct > max ? max : (unsigned)pct;
}

uint32_t coop_world_damage_scaled(uint32_t damage, unsigned pct, uint32_t carry, uint32_t *carry_out) {
    if (!pct) pct = 100;
    if (carry >= 100) carry = 0;
    const uint64_t num = (uint64_t)damage * pct + carry, v = num / 100u;   /* (no damage: the carry comes back as it was) */
    if (carry_out) *carry_out = v > UINT32_MAX ? 0 : (uint32_t)(num % 100u);
    return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
}

unsigned coop_world_damage_rule(const CoopRules *rules) {
    if (!rules || !rules->epoch) return 0;   /* rules with no epoch are no rules */
    if (rules->features.count > COOP_FEATURE_MAX) return 0;   /* (read as coop_world_difficulty reads rule 51) */
    for (unsigned i = 0; i < rules->features.count; i++) {
        const uint8_t *p = rules->features.bytes + 3 * i;
        if (p[0] != COOP_RULE_DAMAGE) continue;
        const int v = (int16_t)(uint16_t)(p[1] | (unsigned)p[2] << 8);
        return v == 1 ? 1 : 0;
    }
    return 0;
}

/* The percentage a life that the OWNER started now would have: an enemy's by the players in the area, a boss's by the members that count for it (the fit ones and the silent ones
   within the grace, this game included, ready or not). */
static unsigned default_pct(const CoopWorld *w, const CoopWorldEnemy *e) {
    return e->boss ? coop_world_boss_pct(w->room.difficulty, popcount(coop_owner_counted(&w->owner, e->id, COOP_WORLD_COUNT_GRACE_MS)))
                   : coop_world_life_pct(w->room.difficulty, coop_world_players(w));
}

/* Another member owns the enemy this game lists, and the rule scales lives: the percentage of its life is that member's, and this game has not been told it yet. */
static int owner_is_another(const CoopWorld *w, const CoopWorldEnemy *e) {
    const int owner = coop_owner_owner(&w->owner, e->id, NULL);
    return w->room.difficulty == COOP_DIFFICULTY_AUTO && owner && owner != w->room.self;
}

/* A life starts here (this game's own first hit, the first total another player sends, or an enemy the others hit before this game listed it). A life has ONE percentage, the
   OWNER's: it is fixed as the owner's life starts, by the owner's count, and told to every game that lists the enemy (a SEED, a hand-over's state), whoever joins or leaves meanwhile. A
   game that does not own the enemy has not been told it when its life starts, so it starts the life at its own count (pct_now, else the count now) and marks it provisional until the owner's
   percentage replaces it (adopt_pct counts the replacements that differ). The owner counts the same members for as long as COOP_WORLD_COUNT_GRACE_MS says, so the two agree unless the
   games see other members for longer than that. This game's carry starts at 0. */
static void start_life(CoopWorld *w, CoopWorldEnemy *e, unsigned pct_now) {
    const unsigned max = e->boss ? COOP_WORLD_BOSS_PCT_MAX : COOP_WORLD_LIFE_PCT_MAX;
    unsigned pct = pct_now ? pct_now : default_pct(w, e);
    if (pct < 100) pct = 100;
    if (pct > max) pct = max;
    e->started = 1, e->pct = pct, e->carry = 0, e->provisional = (uint8_t)owner_is_another(w, e);
}

/* The owner's percentage is this game's for the life it names (a SEED, a hand-over's state): only the life this game has, and a percentage the class allows. The life
   starts here if it had not; another percentage than this game's own restarts its carry; a provisional percentage of a life that had started is the owner's from now on (and
   a different one is counted: the flag of a life that ended is not read, a life that starts again sets it). */
static void adopt_pct(CoopWorld *w, CoopWorldEnemy *e, uint32_t gen, unsigned pct) {
    if (gen != e->gen || !pct_ok(e, pct)) return;
    if (e->started && e->provisional && e->pct != pct) w->stats.pct_replaced++;
    if (!e->started || e->pct != pct) e->carry = 0;
    e->started = 1, e->pct = pct, e->provisional = 0;
}

static uint32_t remaining_of(const CoopWorld *w, const CoopWorldEnemy *e) {
    const uint32_t total = coop_ledger_total(&w->ledger, e->id);
    return total >= e->base ? 0 : e->base - total;
}

/* A free entry, or the memory of a life that nobody lists any more. */
static CoopWorldEnemy *enemy_slot(CoopWorld *w) {
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++)
        if (!w->enemy[i].used) return &w->enemy[i];
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++)
        if (w->enemy[i].gone) return &w->enemy[i];
    return NULL;
}

/* What the owner engine is told of an enemy this game lists: the walk's flags with the class: an ordinary enemy is never a boss to the engine, a boss always is, and
   it is UNREADY until this game says it is ready (coop_world_enemy_ready; the walk's own UNREADY bit is not a boss's readiness, the latch is). */
static unsigned flags_of(const CoopWorldEnemy *e) {
    if (!e->boss) return e->flags & ~COOP_OBJ_BOSS;
    return (e->flags & ~COOP_OBJ_UNREADY) | COOP_OBJ_BOSS | (e->ready ? 0 : COOP_OBJ_UNREADY);
}

int coop_world_enemy_list(CoopWorld *w, CoopObjectId id, uint32_t base_life, unsigned flags, uint64_t now) {
    CoopWorldEnemy *e = enemy_find(w, id);
    const int boss = e ? e->boss : (flags & COOP_OBJ_BOSS) != 0;   /* its class is the first listing's */
    if (!coop_world_on(w, boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES) || id.session || !id.key || !base_life || base_life > COOP_WORLD_BASE_LIFE_MAX ||
        (flags & ~COOP_OBJ_FLAGS))
        return 0;
    int created = 0, fresh = 0;
    if (!e) {   /* the first listing: its life is the one alive (or the one that ended, for a game that learns of a kill it has not seen) */
        if (!(e = enemy_slot(w))) return 0;
        memset(e, 0, sizeof *e);
        const uint32_t dead = coop_ledger_killed(&w->ledger, id);
        e->used = 1, e->id = id, e->base = base_life * COOP_WORLD_LIFE_UNIT, e->gen = dead ? dead : 1, e->boss = (uint8_t)boss;
        created = fresh = 1;
    } else if (e->gone) {
        e->gone = 0;
        if (enemy_killed(w, e)) {   /* listed again after its life ended and this game's actor left: a respawn, the next life */
            e->gen = coop_ledger_gen(&w->ledger, id), e->started = 0, e->pct = 0, e->forgot = 0;
            fresh = 1;
        }
    }
    if (enemy_killed(w, e)) return 1;   /* a dead life is not offered to the election again */
    if (fresh) {
        coop_ledger_cap(&w->ledger, id, 2 * e->base, now);   /* no player's total can be more than twice the life */
        if (coop_ledger_total(&w->ledger, id) > 0) start_life(w, e, 0);   /* the others hit it before this game listed it */
    }
    e->flags = (uint8_t)flags;
    if (!coop_owner_list(&w->owner, id, flags_of(e), now)) {
        if (created) memset(e, 0, sizeof *e);
        return 0;
    }
    return 1;
}

void coop_world_enemy_unlist(CoopWorld *w, CoopObjectId id, uint64_t now) {
    CoopWorldEnemy *e = w->running ? enemy_find(w, id) : NULL;
    if (!e) return;
    coop_owner_unlist(&w->owner, id, now);
    e->ready = 0;   /* readiness belongs to the actor's body: a boss listed again is a new visit */
    if (e->started || enemy_killed(w, e)) e->gone = 1;   /* a life that started or ended is remembered (its percentage; whether a listing again is a respawn) */
    else memset(e, 0, sizeof *e);
}

int coop_world_enemy_ready(CoopWorld *w, CoopObjectId id, int ready, uint64_t now) {
    CoopWorldEnemy *e = enemies_on(w) ? enemy_find(w, id) : NULL;
    if (!e || !e->boss || e->gone || enemy_killed(w, e)) return 0;   /* (only a listed, living boss has a readiness) */
    if (ready && !e->ready) {
        e->ready = 1;   /* latched: nothing below clears it until the actor, the area, the room or the life ends */
        coop_owner_list(&w->owner, id, flags_of(e), now);   /* the election hears it with the next list, not with the next walk */
    }
    return e->ready;
}

int coop_world_enemy_view(const CoopWorld *w, CoopObjectId id, CoopWorldEnemyView *out) {
    const CoopWorldEnemy *e = enemies_on(w) ? enemy_find(w, id) : NULL;
    if (!e || e->gone || !out) return 0;
    const int owner = coop_owner_owner(&w->owner, id, NULL), killed = enemy_killed(w, e);
    out->owner = owner, out->mine = owner == w->room.self, out->boss = e->boss, out->ready = e->ready, out->started = e->started, out->killed = killed, out->gen = e->gen;
    out->provisional = e->started ? e->provisional : owner_is_another(w, e);
    out->pct = e->started ? e->pct : default_pct(w, e);
    out->listers = popcount(coop_owner_listers(&w->owner, id)), out->carry = e->started ? e->carry : 0;
    out->total = killed ? 0 : coop_ledger_total(&w->ledger, id);
    out->remaining = killed ? 0 : remaining_of(w, e);
    out->base = e->base;
    return 1;
}

uint32_t coop_world_enemy_hit(CoopWorld *w, CoopObjectId id, uint32_t damage, unsigned pct_now, uint64_t now) {
    CoopWorldEnemy *e = damage && enemies_on(w) ? enemy_find(w, id) : NULL;
    if (!e || e->gone || enemy_killed(w, e)) return 0;
    if (!e->started) start_life(w, e, pct_now);
    if (e->provisional) w->stats.hits_provisional++;
    uint32_t units, carry = e->carry;
    if (e->boss) units = coop_world_scaled_damage_carry(damage, e->pct, carry, &carry), e->carry = (uint16_t)carry;   /* (a boss: this game's own hits count exactly what the percentage says) */
    else units = coop_world_scaled_damage(damage, e->pct);
    coop_ledger_hit(&w->ledger, id, units, now);
    coop_owner_fight(&w->owner, id, e->boss, now);
    w->stats.enemy_hits++;
    return remaining_of(w, e);
}

int coop_world_enemy_kill(CoopWorld *w, CoopObjectId id, uint64_t now) {
    CoopWorldEnemy *e = enemies_on(w) ? enemy_find(w, id) : NULL;
    if (!e || enemy_killed(w, e)) return 0;   /* (a life the room has ended already: the game's own death flow after the owner's word is no new kill) */
    if (coop_owner_owner(&w->owner, id, NULL) != w->room.self && coop_ledger_total(&w->ledger, id) < e->base) return w->stats.kills_refused++, 0;
    if (!coop_ledger_kill(&w->ledger, id, e->gen, now)) return 0;
    own_put(w, id, 1, e->gen);
    coop_owner_forget(&w->owner, id), e->forgot = 1;
    w->stats.kills_sent++;
    return 1;
}

int coop_world_room_killed(const CoopWorld *w, CoopObjectId id) {
    const CoopWorldEnemy *e = enemies_on(w) ? enemy_find(w, id) : NULL;
    return e && !e->gone && enemy_killed(w, e) && !own_has(w, w->room.area, id, 1, e->gen);
}

int coop_world_enemy_hint(CoopWorld *w, CoopObjectId id, float mine_m, float owner_m, uint64_t now) {
    const CoopWorldEnemy *e = enemies_on(w) ? enemy_find(w, id) : NULL;
    if (!e || e->gone || e->boss || enemy_killed(w, e)) return 0;   /* (a boss is never asked for by distance) */
    return coop_owner_hint(&w->owner, id, mine_m, owner_m, now);
}

/* The questions the owner engine raised in this frame's calls, now that they are over: an enemy this game lists and that is alive is handed over with
   every player's total (a state that cannot carry them is no hand-over: it would heal), any other is declined. */
static void answer_asks(CoopWorld *w, uint64_t now) {
    for (unsigned i = 0; i < w->asks; i++) {
        const CoopWorldAsk a = w->ask[i];
        const CoopWorldEnemy *e = enemies_on(w) ? enemy_find(w, a.id) : NULL;
        uint8_t state[COOP_OWNER_STATE_MAX];
        size_t n = 0;
        int give = e && !e->gone && !enemy_killed(w, e);
        if (give) {
            n = coop_ledger_seed_pack(&w->ledger, a.id, e->started ? e->pct : default_pct(w, e), state, sizeof state);
            give = n || !coop_ledger_total(&w->ledger, a.id);
        }
        if (give) {
            if (coop_owner_answer(&w->owner, a.id, a.member, state, n, now)) w->stats.handovers_given++;
        } else if (coop_owner_decline(&w->owner, a.id, a.member, now)) {
            w->stats.asks_declined++;
        }
    }
    w->asks = 0;
}

/* A life this game lists that ended without a death (this game's own abandon or another game's RESET) starts over here: the next generation and no life yet (its
   first total, own or remote, or a SEED, starts it with its percentage). The game side's readiness is a fact of the actor and stays. */
static void restart_life(CoopWorldEnemy *e, uint32_t gen) {
    e->gen = gen, e->started = 0;
}

/* An enemy this game lists, with a life that has totals, that no fit member lists ready (this game included: an ordinary enemy and a ready boss are listed ready,
   so this is a boss that only unready copies list): nobody can decide its death. */
static int orphaned(const CoopWorld *w, const CoopWorldEnemy *e) {
    if (!e->started) return 0;
    return (coop_owner_listers(&w->owner, e->id) & 1u << w->room.self) && !coop_owner_ready_listers(&w->owner, e->id) && !coop_owner_downed_listers(&w->owner, e->id);
}

/* Once a frame, after the engines: a life the room ended leaves the election (the engine is told once), a life that ended without a death starts over, a life
   another game began (its first total arrived) starts here at the count this game sees now (provisional, if another game owns it, until that game's percentage arrives), a
   provisional life of an enemy this game owns now (the owner left or was replaced) is no longer provisional: its percentage is the life's, and a boss that has been
   orphaned for COOP_WORLD_ABANDON_MS is abandoned: its life ends here and everyone is told (a RESET), so that a game that comes back to a Gohma of full life does not meet
   the totals of a fight nobody is in. */
static void enemies_frame(CoopWorld *w, uint64_t now) {
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) {
        CoopWorldEnemy *e = &w->enemy[i];
        if (!e->used) continue;
        if (e->provisional && !e->gone && coop_owner_owner(&w->owner, e->id, NULL) == w->room.self) e->provisional = 0;
        if (enemy_killed(w, e)) {
            if (!e->forgot) coop_owner_forget(&w->owner, e->id), e->forgot = 1;
        } else if (coop_ledger_gen(&w->ledger, e->id) > e->gen) {
            restart_life(e, coop_ledger_gen(&w->ledger, e->id));
        } else if (!e->started && coop_ledger_total(&w->ledger, e->id) > 0) {
            start_life(w, e, 0);
        } else if (orphaned(w, e)) {
            if (!e->orphan_ms) {
                e->orphan_ms = now ? now : 1;
            } else if (now - e->orphan_ms >= COOP_WORLD_ABANDON_MS) {
                if (coop_ledger_abandon(&w->ledger, e->id, now)) w->stats.resets_sent++;   /* (the next frame sees the generation and starts the life over) */
            }
        } else {
            e->orphan_ms = 0;
        }
    }
}

/* Once a frame, after enemies_frame: this game, as the owner of an enemy whose life has started, tells each fit member that lists it one SEED, the first time that
   member is seen listing it (a newcomer to the enemy: it may have missed totals of players that are gone, which only this game's ledger still holds, and does not
   know the life's percentage, which no message carries): every player's total of the life and the percentage, as a reliable event. A copy seeds nobody. A member
   that stops listing it is a newcomer again when it lists it again; a SEED the session had no room for is tried again next frame. A game that becomes the owner
   (a hand-over, a vacancy) tells every member that lists it, once. */
static void seeds_frame(CoopWorld *w) {
    if (!enemies_on(w)) return;
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) {
        CoopWorldEnemy *e = &w->enemy[i];
        if (!e->used || e->gone || enemy_killed(w, e)) continue;
        if (!e->started || coop_owner_owner(&w->owner, e->id, NULL) != w->room.self) {   /* (a copy tells nobody, and a life that starts again tells again) */
            e->seeded = 0;
            continue;
        }
        const uint32_t to = coop_owner_listers(&w->owner, e->id) & ~(1u << w->room.self);
        e->seeded &= (uint16_t)to;
        for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
            if (!((to & ~(uint32_t)e->seeded) >> m & 1)) continue;
            uint8_t buf[COOP_OWNER_STATE_MAX];
            const size_t n = coop_ledger_seed_pack(&w->ledger, e->id, e->pct, buf, sizeof buf);
            if (!n || !to_one(w, m, 1, buf, n)) break;   /* (no totals to tell; or the session has no room: the next frame) */
            e->seeded |= (uint16_t)(1u << m);
            w->stats.seeds_sent++;
        }
    }
}
