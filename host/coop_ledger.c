/* (longshot) The shared world's ledgers: see coop_ledger.h for what each figure is merged by and docs/coop.md for the consent boundary.
   Game-free: no allocation, no socket, no guest memory.

   Adapted from daurosk/oot-remake-multiplayer at 866b2b86, used with the author's permission: the shape of the retained world
   (server/world.cpp, breaks replayed to a player who enters the scene; marked SPDX-License-Identifier: GPL-3.0-or-later in his project) and
   of the newcomer's ask (DROP_ASK of lichii/hook/coop_drops.cpp, marked GPL-3.0-or-later there too), and the idea that a kill is
   remembered per scene and told to a player who comes later (server/session.hpp dead_: that file has no notice of its own, it comes from
   his project, which is licensed under the GPL version 3 (its LICENSE file) and whose other files are marked GPL-3.0-or-later). None of
   their code is copied: their server holds these, this keeps them on every peer, merged by union and by the highest value, with the
   cumulative per-player totals that docs/coop.md describes for damage. */
#include "coop_ledger.h"

#include <string.h>

/* ---- bytes */

static void put8(uint8_t **p, unsigned v) { *(*p)++ = (uint8_t)v; }
static void put16(uint8_t **p, unsigned v) { for (int i = 0; i < 2; i++) *(*p)++ = (uint8_t)(v >> (8 * i)); }
static void put32(uint8_t **p, uint32_t v) { for (int i = 0; i < 4; i++) *(*p)++ = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t **p, uint64_t v) { for (int i = 0; i < 8; i++) *(*p)++ = (uint8_t)(v >> (8 * i)); }
static void putid(uint8_t **p, CoopObjectId id) { put64(p, id.session), put64(p, id.key); }
typedef struct { const uint8_t *p; size_t n; int bad; } Rd;
static uint8_t rd8(Rd *r) { if (!r->n) { r->bad = 1; return 0; } r->n--; return *r->p++; }
static uint16_t rd16(Rd *r) { uint16_t v = 0; for (int i = 0; i < 2; i++) v = (uint16_t)(v | (unsigned)rd8(r) << (8 * i)); return v; }
static uint32_t rd32(Rd *r) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (uint32_t)rd8(r) << (8 * i); return v; }
static uint64_t rd64(Rd *r) { uint64_t v = 0; for (int i = 0; i < 8; i++) v |= (uint64_t)rd8(r) << (8 * i); return v; }
static CoopObjectId rdid(Rd *r) { CoopObjectId id; id.session = rd64(r), id.key = rd64(r); return id; }
static int head_ok(Rd *r, int type) { return rd8(r) == COOP_LEDGER_VERSION && rd8(r) == (unsigned)type; }
static int id_ok(CoopObjectId id) { return id.key != 0; }

int coop_ledger_type(const uint8_t *bytes, size_t n) {
    if (!bytes || n < 2 || bytes[0] != COOP_LEDGER_VERSION) return 0;
    return bytes[1] >= COOP_LEDGER_DAMAGE && bytes[1] <= COOP_LEDGER_SEED ? bytes[1] : 0;
}

static int damage_ok(const CoopLedgerDamageMsg *m) {
    if (!m->area || !id_ok(m->id) || m->gen < 1 || m->gen > COOP_LEDGER_GEN_MAX || !m->n || m->n > COOP_LEDGER_DAMAGE_MAX) return 0;
    for (unsigned i = 0; i < m->n; i++) {
        if (!m->e[i].session || m->e[i].total > COOP_LEDGER_TOTAL_MAX) return 0;
        for (unsigned j = 0; j < i; j++)
            if (m->e[j].session == m->e[i].session) return 0;
    }
    return 1;
}

size_t coop_ledger_damage_pack(uint8_t *out, size_t cap, const CoopLedgerDamageMsg *m) {
    if (!out || !m || !damage_ok(m) || cap < COOP_LEDGER_DAMAGE_HEAD + 12u * m->n) return 0;
    uint8_t *w = out;
    put8(&w, COOP_LEDGER_VERSION), put8(&w, COOP_LEDGER_DAMAGE), put64(&w, m->area), putid(&w, m->id), put32(&w, m->gen), put8(&w, m->n);
    for (unsigned i = 0; i < m->n; i++) put64(&w, m->e[i].session), put32(&w, m->e[i].total);
    return (size_t)(w - out);
}

int coop_ledger_damage_parse(const uint8_t *bytes, size_t n, CoopLedgerDamageMsg *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopLedgerDamageMsg m;
    memset(&m, 0, sizeof m);
    if (!head_ok(&r, COOP_LEDGER_DAMAGE)) return 0;
    m.area = rd64(&r), m.id = rdid(&r), m.gen = rd32(&r), m.n = rd8(&r);
    if (r.bad || m.n > COOP_LEDGER_DAMAGE_MAX) return 0;
    for (unsigned i = 0; i < m.n; i++) m.e[i].session = rd64(&r), m.e[i].total = rd32(&r);
    if (r.bad || r.n || !damage_ok(&m)) return 0;
    *out = m;
    return 1;
}

static int seed_ok(const CoopLedgerSeedMsg *m) {
    if (!m->area || !id_ok(m->id) || m->gen < 1 || m->gen > COOP_LEDGER_GEN_MAX || m->pct < COOP_LEDGER_PCT_MIN || m->pct > COOP_LEDGER_PCT_MAX || !m->n ||
        m->n > COOP_LEDGER_DAMAGE_MAX)
        return 0;
    for (unsigned i = 0; i < m->n; i++) {
        if (!m->e[i].session || m->e[i].total > COOP_LEDGER_TOTAL_MAX) return 0;
        for (unsigned j = 0; j < i; j++)
            if (m->e[j].session == m->e[i].session) return 0;
    }
    return 1;
}

size_t coop_ledger_seed_msg_pack(uint8_t *out, size_t cap, const CoopLedgerSeedMsg *m) {
    if (!out || !m || !seed_ok(m) || cap < COOP_LEDGER_SEED_HEAD + 12u * m->n) return 0;
    uint8_t *w = out;
    put8(&w, COOP_LEDGER_VERSION), put8(&w, COOP_LEDGER_SEED), put64(&w, m->area), putid(&w, m->id), put32(&w, m->gen), put16(&w, m->pct), put8(&w, m->n);
    for (unsigned i = 0; i < m->n; i++) put64(&w, m->e[i].session), put32(&w, m->e[i].total);
    return (size_t)(w - out);
}

int coop_ledger_seed_msg_parse(const uint8_t *bytes, size_t n, CoopLedgerSeedMsg *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopLedgerSeedMsg m;
    memset(&m, 0, sizeof m);
    if (!head_ok(&r, COOP_LEDGER_SEED)) return 0;
    m.area = rd64(&r), m.id = rdid(&r), m.gen = rd32(&r), m.pct = rd16(&r), m.n = rd8(&r);
    if (r.bad || m.n > COOP_LEDGER_DAMAGE_MAX) return 0;
    for (unsigned i = 0; i < m.n; i++) m.e[i].session = rd64(&r), m.e[i].total = rd32(&r);
    if (r.bad || r.n || !seed_ok(&m)) return 0;
    *out = m;
    return 1;
}

/* a kill-set entry's value: the generation, and ABANDONED when that generation ended without a death (coop_ledger_abandon; sent as a RESET) */
enum { ABANDONED = 1u << 30 };
static uint32_t gen_part(uint32_t value) { return value & ~(uint32_t)ABANDONED; }

/* the value of an entry of a SET: a break's 1, a kill's or an abandoned generation's (the flag is allowed there only) */
static int set_value_ok(int kind, uint32_t v) { return kind == COOP_LEDGER_BREAK ? v == 1 : gen_part(v) >= 1 && gen_part(v) <= COOP_LEDGER_GEN_MAX; }

static int value_ok(int kind, uint32_t v) { return kind == COOP_LEDGER_BREAK ? v == 1 : v >= 1 && v <= COOP_LEDGER_GEN_MAX; }

static int delta_ok(const CoopLedgerDeltaMsg *m) {
    if (!m->area || (m->kind != COOP_LEDGER_BREAK && m->kind != COOP_LEDGER_KILL && m->kind != COOP_LEDGER_RESET) || !m->n || m->n > COOP_LEDGER_DAMAGE_MAX) return 0;
    for (unsigned i = 0; i < m->n; i++)
        if (!id_ok(m->e[i].id) || !value_ok(m->kind, m->e[i].value)) return 0;
    return 1;
}

size_t coop_ledger_delta_pack(uint8_t *out, size_t cap, const CoopLedgerDeltaMsg *m) {
    if (!out || !m || !delta_ok(m) || cap < COOP_LEDGER_DELTA_HEAD + 20u * m->n) return 0;
    uint8_t *w = out;
    put8(&w, COOP_LEDGER_VERSION), put8(&w, COOP_LEDGER_DELTA), put64(&w, m->area), put8(&w, m->kind), put8(&w, m->n);
    for (unsigned i = 0; i < m->n; i++) putid(&w, m->e[i].id), put32(&w, m->e[i].value);
    return (size_t)(w - out);
}

int coop_ledger_delta_parse(const uint8_t *bytes, size_t n, CoopLedgerDeltaMsg *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopLedgerDeltaMsg m;
    memset(&m, 0, sizeof m);
    if (!head_ok(&r, COOP_LEDGER_DELTA)) return 0;
    m.area = rd64(&r), m.kind = rd8(&r), m.n = rd8(&r);
    if (r.bad || m.n > COOP_LEDGER_DAMAGE_MAX) return 0;
    for (unsigned i = 0; i < m.n; i++) m.e[i].id = rdid(&r), m.e[i].value = rd32(&r);
    if (r.bad || r.n || !delta_ok(&m)) return 0;
    *out = m;
    return 1;
}

static int set_ask_ok(const CoopLedgerSetAsk *m) {
    return m->area && m->kinds >= 1 && m->kinds <= 3 && m->attempt < COOP_LEDGER_ASK_TRIES && m->breaks <= COOP_LEDGER_BREAKS && m->kills <= COOP_LEDGER_KILLS;
}

size_t coop_ledger_set_ask_pack(uint8_t *out, size_t cap, const CoopLedgerSetAsk *m) {
    if (!out || !m || !set_ask_ok(m) || cap < COOP_LEDGER_SET_ASK_BYTES) return 0;
    uint8_t *w = out;
    put8(&w, COOP_LEDGER_VERSION), put8(&w, COOP_LEDGER_SET_ASK), put64(&w, m->area), put8(&w, m->kinds), put8(&w, m->attempt);
    put16(&w, m->breaks), put16(&w, m->kills), put64(&w, m->digest);
    return (size_t)(w - out);
}

int coop_ledger_set_ask_parse(const uint8_t *bytes, size_t n, CoopLedgerSetAsk *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopLedgerSetAsk m;
    memset(&m, 0, sizeof m);
    if (!head_ok(&r, COOP_LEDGER_SET_ASK)) return 0;
    m.area = rd64(&r), m.kinds = rd8(&r), m.attempt = rd8(&r), m.breaks = rd16(&r), m.kills = rd16(&r), m.digest = rd64(&r);
    if (r.bad || r.n || !set_ask_ok(&m)) return 0;
    *out = m;
    return 1;
}

int coop_ledger_set_head(const uint8_t *bytes, size_t n, CoopLedgerSetHead *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopLedgerSetHead h;
    memset(&h, 0, sizeof h);
    if (!head_ok(&r, COOP_LEDGER_SET)) return 0;
    h.area = rd64(&r), h.breaks = rd16(&r), h.kills = rd16(&r);
    if (r.bad || !h.area || h.breaks > COOP_LEDGER_BREAKS || h.kills > COOP_LEDGER_KILLS || r.n != 20u * ((unsigned)h.breaks + h.kills)) return 0;
    for (unsigned i = 0; i < (unsigned)h.breaks + h.kills; i++) {
        const CoopObjectId id = rdid(&r);
        const uint32_t v = rd32(&r);
        if (!id_ok(id) || !set_value_ok(i < h.breaks ? COOP_LEDGER_BREAK : COOP_LEDGER_KILL, v)) return 0;
    }
    *out = h;
    return 1;
}

static int made_ask_ok(const CoopMadeAsk *m) {
    if (!m->maker || !m->n || m->n > COOP_LEDGER_ASK_MAX) return 0;
    for (unsigned i = 0; i < m->n; i++)
        if (!m->counter[i] || m->counter[i] > COOP_MADE_MAX) return 0;
    return 1;
}

size_t coop_made_ask_pack(uint8_t *out, size_t cap, const CoopMadeAsk *m) {
    if (!out || !m || !made_ask_ok(m) || cap < COOP_LEDGER_MADE_ASK_HEAD + 4u * m->n) return 0;
    uint8_t *w = out;
    put8(&w, COOP_LEDGER_VERSION), put8(&w, COOP_LEDGER_MADE_ASK), put64(&w, m->maker), put8(&w, m->n);
    for (unsigned i = 0; i < m->n; i++) put32(&w, m->counter[i]);
    return (size_t)(w - out);
}

int coop_made_ask_parse(const uint8_t *bytes, size_t n, CoopMadeAsk *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopMadeAsk m;
    memset(&m, 0, sizeof m);
    if (!head_ok(&r, COOP_LEDGER_MADE_ASK)) return 0;
    m.maker = rd64(&r), m.n = rd8(&r);
    if (r.bad || m.n > COOP_LEDGER_ASK_MAX) return 0;
    for (unsigned i = 0; i < m.n; i++) m.counter[i] = rd32(&r);
    if (r.bad || r.n || !made_ask_ok(&m)) return 0;
    *out = m;
    return 1;
}

/* ---- made ids */

int coop_made_next(CoopMadeMaker *m, CoopObjectId *id) {
    if (!m || !id || !m->session || m->last >= COOP_MADE_MAX) return 0;
    id->session = m->session, id->key = ++m->last;
    return 1;
}

/* ---- state */

static uint64_t clock_of(CoopLedger *l, uint64_t now) {
    if (!now) now = 1;
    if (now < l->now) now = l->now;
    return l->now = now;
}

static int accepted(const CoopLedger *l, int m) {
    return m >= 1 && m <= COOP_LEDGER_MEMBERS && m != l->self && (l->accepted >> m & 1) && l->session[m];
}

void coop_ledger_init(CoopLedger *l, int self, const CoopLedgerSink *sink) {
    memset(l, 0, sizeof *l);
    l->self = self >= 1 && self <= COOP_LEDGER_MEMBERS ? self : 1;
    if (sink) l->sink = *sink;
}

void coop_ledger_roster(CoopLedger *l, const uint64_t sessions[COOP_LEDGER_MEMBERS + 1], uint32_t accepted_mask, uint64_t now) {
    clock_of(l, now);
    for (int m = 1; m <= COOP_LEDGER_MEMBERS; m++) {
        const uint64_t session = sessions ? sessions[m] : 0;
        const int acc = m != l->self && session && (accepted_mask >> m & 1);
        if (l->session[m] != session || (m != l->self && (l->accepted >> m & 1) && !acc)) {
            l->answered_ms[m] = 0;
            l->ask_to &= ~(1u << m);
        }
        l->session[m] = session;
        if (acc) l->accepted |= 1u << m;
        else l->accepted &= ~(1u << m);
    }
}

enum { ASK_NONE, ASK_WANT, ASK_ASKING, ASK_DONE };

static CoopLedgerArea *area_find(const CoopLedger *l, uint64_t area) {
    for (unsigned i = 0; i < COOP_LEDGER_AREAS; i++)
        if (l->a[i].used && l->a[i].area == area) return (CoopLedgerArea *)&l->a[i];
    return NULL;
}

static CoopLedgerArea *area_get(CoopLedger *l, uint64_t area, uint64_t now) {
    CoopLedgerArea *a = area_find(l, area), *oldest = NULL;
    if (a) return a;
    for (unsigned i = 0; i < COOP_LEDGER_AREAS; i++) {
        if (!l->a[i].used) { oldest = &l->a[i]; break; }
        if (l->a[i].area != l->area && (!oldest || l->a[i].seen_ms < oldest->seen_ms)) oldest = &l->a[i];
    }
    if (!oldest) return NULL;
    memset(oldest, 0, sizeof *oldest);
    oldest->used = 1, oldest->area = area, oldest->seen_ms = now;
    return oldest;
}

/* ---- sets */

static uint64_t mix(int kind, CoopObjectId id, uint32_t value) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ (uint64_t)kind;
    h = (h ^ id.session) * 0xBF58476D1CE4E5B9ull, h ^= h >> 31;
    h = (h ^ id.key) * 0x94D049BB133111EBull, h ^= h >> 29;
    h = (h ^ value) * 0xD6E8FEB86659FD93ull;
    return h ^ (h >> 32);
}

/* What an area's sets hold, order independent: the XOR of a hash of every entry. */
static uint64_t digest_of(const CoopLedgerArea *a, int kinds) {
    uint64_t d = 0;
    if (kinds & COOP_LEDGER_BREAK)
        for (unsigned i = 0; i < a->nb; i++) d ^= mix(COOP_LEDGER_BREAK, a->b[i].id, a->b[i].value);
    if (kinds & COOP_LEDGER_KILL)
        for (unsigned i = 0; i < a->nk; i++) d ^= mix(COOP_LEDGER_KILL, a->k[i].id, a->k[i].value);
    return d;
}


static CoopLedgerEntry *set_find(const CoopLedgerArea *a, int kind, CoopObjectId id, uint32_t flag) {
    const CoopLedgerEntry *s = kind == COOP_LEDGER_BREAK ? a->b : a->k;
    const unsigned n = kind == COOP_LEDGER_BREAK ? a->nb : a->nk;
    for (unsigned i = 0; i < n; i++)
        if (s[i].id.key == id.key && s[i].id.session == id.session && (kind == COOP_LEDGER_BREAK || (s[i].value & ABANDONED) == flag)) return (CoopLedgerEntry *)&s[i];
    return NULL;
}

/* the damage of an enemy whose generation is at most `gen` is over */
static void damage_forget(CoopLedger *l, uint64_t area, CoopObjectId id, uint32_t gen) {
    for (unsigned i = 0; i < COOP_LEDGER_OBJECTS; i++) {
        CoopLedgerDamage *d = &l->d[i];
        if (d->used && d->area == area && d->id.key == id.key && d->id.session == id.session && d->gen <= gen) memset(d, 0, sizeof *d);
    }
}

static void ahead_release(CoopLedger *l, uint64_t area, CoopObjectId id, uint32_t gen);
enum { PUT_FULL = -1, PUT_SAME = 0, PUT_NEW = 1, PUT_RAISED = 2 };
static int set_put(CoopLedger *l, CoopLedgerArea *a, int kind, CoopObjectId id, uint32_t value) {
    const uint32_t flag = kind == COOP_LEDGER_KILL ? value & ABANDONED : 0;   /* a generation that ended without a death is an entry of its own beside the kill of the same enemy */
    CoopLedgerEntry *e = set_find(a, kind, id, flag);
    if (e) {
        if (gen_part(value) <= gen_part(e->value)) return PUT_SAME;
        e->value = value;
        if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, gen_part(value) + 1);
        return PUT_RAISED;
    }
    if (kind == COOP_LEDGER_BREAK ? a->nb >= COOP_LEDGER_BREAKS : a->nk >= COOP_LEDGER_KILLS) return l->stats.full++, PUT_FULL;
    e = kind == COOP_LEDGER_BREAK ? &a->b[a->nb++] : &a->k[a->nk++];
    e->id = id, e->value = value, e->pending = 0;
    if (kind == COOP_LEDGER_KILL) damage_forget(l, a->area, id, gen_part(value)), ahead_release(l, a->area, id, gen_part(value) + 1);
    return PUT_NEW;
}

int coop_ledger_broken(const CoopLedger *l, CoopObjectId id) {
    const CoopLedgerArea *a = l->area ? area_find(l, l->area) : NULL;
    return a && set_find(a, COOP_LEDGER_BREAK, id, 0) != NULL;
}

uint32_t coop_ledger_killed(const CoopLedger *l, CoopObjectId id) {
    const CoopLedgerArea *a = l->area ? area_find(l, l->area) : NULL;
    const CoopLedgerEntry *e = a ? set_find(a, COOP_LEDGER_KILL, id, 0) : NULL;
    return e ? e->value : 0;
}

uint32_t coop_ledger_abandoned(const CoopLedger *l, CoopObjectId id) {
    const CoopLedgerArea *a = l->area ? area_find(l, l->area) : NULL;
    const CoopLedgerEntry *e = a ? set_find(a, COOP_LEDGER_KILL, id, ABANDONED) : NULL;
    return e ? gen_part(e->value) : 0;
}

uint32_t coop_ledger_gen(const CoopLedger *l, CoopObjectId id) {
    const uint32_t dead = coop_ledger_killed(l, id), gone = coop_ledger_abandoned(l, id);
    return (dead > gone ? dead : gone) + 1;
}

unsigned coop_ledger_count(const CoopLedger *l, int kind) {
    const CoopLedgerArea *a = l->area ? area_find(l, l->area) : NULL;
    return !a ? 0 : kind == COOP_LEDGER_BREAK ? a->nb : kind == COOP_LEDGER_KILL ? a->nk : 0;
}

/* Send this game's own new entries of the current area, up to 16 of a kind at a time (a kill set's abandoned generations go as RESET). An entry stays pending until the session had room. */
static void flush_sets(CoopLedger *l) {
    CoopLedgerArea *a = l->area ? area_find(l, l->area) : NULL;
    if (!a || !l->sink.send) return;
    for (int kind = COOP_LEDGER_BREAK; kind <= COOP_LEDGER_RESET; kind <<= 1) {
        CoopLedgerEntry *s = kind == COOP_LEDGER_BREAK ? a->b : a->k;
        const unsigned n = kind == COOP_LEDGER_BREAK ? a->nb : a->nk;
        for (;;) {
            CoopLedgerDeltaMsg m;
            CoopLedgerEntry *picked[COOP_LEDGER_DAMAGE_MAX];
            uint8_t buf[COOP_LEDGER_DELTA_HEAD + 20 * COOP_LEDGER_DAMAGE_MAX];
            memset(&m, 0, sizeof m);
            m.area = a->area, m.kind = (uint8_t)kind;
            for (unsigned i = 0; i < n && m.n < COOP_LEDGER_DAMAGE_MAX; i++)
                if (s[i].pending && (kind == COOP_LEDGER_BREAK || ((s[i].value & ABANDONED) != 0) == (kind == COOP_LEDGER_RESET)))
                    picked[m.n] = &s[i], m.e[m.n].id = s[i].id, m.e[m.n].value = gen_part(s[i].value), m.n++;
            if (!m.n) break;
            const size_t len = coop_ledger_delta_pack(buf, sizeof buf, &m);
            if (!len || !l->sink.send(l->sink.user, 0, a->area, 1, buf, len)) return;   /* no room: the rest waits for the next tick */
            for (unsigned i = 0; i < m.n; i++) picked[i]->pending = 0;
        }
    }
}

static int local_put(CoopLedger *l, int kind, CoopObjectId id, uint32_t value, uint64_t now) {
    now = clock_of(l, now);
    CoopLedgerArea *a = l->area && id_ok(id) && set_value_ok(kind, value) ? area_get(l, l->area, now) : NULL;
    if (!a) return 0;
    const int r = set_put(l, a, kind, id, value);
    if (r == PUT_FULL || r == PUT_SAME) return 0;
    set_find(a, kind, id, kind == COOP_LEDGER_KILL ? value & ABANDONED : 0)->pending = 1;   /* sent with the others made this tick, as one DELTA of up to 16 (the session queues only 8 events) */
    return 1;
}

int coop_ledger_break(CoopLedger *l, CoopObjectId id, uint64_t now) { return local_put(l, COOP_LEDGER_BREAK, id, 1, now); }
int coop_ledger_kill(CoopLedger *l, CoopObjectId id, uint32_t gen, uint64_t now) { return gen & ABANDONED ? 0 : local_put(l, COOP_LEDGER_KILL, id, gen, now); }   /* (a generation, never the flag of an abandoned one) */
int coop_ledger_abandon(CoopLedger *l, CoopObjectId id, uint64_t now) {
    const uint32_t gen = coop_ledger_gen(l, id);
    return gen > COOP_LEDGER_GEN_MAX ? 0 : local_put(l, COOP_LEDGER_KILL, id, gen | ABANDONED, now);
}

void coop_ledger_area(CoopLedger *l, uint64_t area, uint64_t now) {
    now = clock_of(l, now);
    if (area == l->area) return;
    flush_sets(l);                                       /* what this game broke on its way out */
    for (unsigned i = 0; i < COOP_LEDGER_OBJECTS; i++)   /* the totals of the area left mean nothing in the next */
        if (l->d[i].used && l->d[i].area != area) memset(&l->d[i], 0, sizeof l->d[i]);
    l->area = area;
    l->ask_state = ASK_NONE, l->ask_tries = 0, l->ask_to = 0, l->ask_sync = 0;
    if (!area) return;
    CoopLedgerArea *a = area_get(l, area, now);
    if (a) a->seen_ms = now;
    l->ask_state = ASK_WANT, l->ask_since = now;
}

/* ---- damage */

static CoopLedgerDamage *dmg_find(const CoopLedger *l, uint64_t area, CoopObjectId id) {
    for (unsigned i = 0; i < COOP_LEDGER_OBJECTS; i++) {
        const CoopLedgerDamage *d = &l->d[i];
        if (d->used && d->area == area && d->id.key == id.key && d->id.session == id.session) return (CoopLedgerDamage *)d;
    }
    return NULL;
}

/* the entry of this enemy's current generation: a fresh one when it has none or only an older one */
static CoopLedgerDamage *dmg_get(CoopLedger *l, uint64_t area, CoopObjectId id, uint32_t gen) {
    CoopLedgerDamage *d = dmg_find(l, area, id);
    if (d && d->gen >= gen) return d;
    if (!d)
        for (unsigned i = 0; i < COOP_LEDGER_OBJECTS && !d; i++)
            if (!l->d[i].used) d = &l->d[i];
    if (!d) return l->stats.full++, NULL;
    const uint32_t cap = d->used ? d->cap : COOP_LEDGER_TOTAL_MAX;
    memset(d, 0, sizeof *d);
    d->used = 1, d->area = area, d->id = id, d->gen = gen, d->cap = cap;
    return d;
}

static int slot_of(CoopLedgerDamage *d, uint64_t session, int create) {
    for (unsigned i = 0; i < d->n; i++)
        if (d->session[i] == session) return (int)i;
    if (!create || d->n >= COOP_LEDGER_PLAYERS) return -1;
    d->session[d->n] = session, d->total[d->n] = 0;
    return (int)d->n++;
}

void coop_ledger_cap(CoopLedger *l, CoopObjectId id, uint32_t cap, uint64_t now) {
    clock_of(l, now);
    if (!l->area || !id_ok(id) || !cap) return;
    if (cap > COOP_LEDGER_TOTAL_MAX) cap = COOP_LEDGER_TOTAL_MAX;
    CoopLedgerDamage *d = dmg_get(l, l->area, id, coop_ledger_gen(l, id));
    if (!d) return;
    d->cap = cap;
    for (unsigned i = 0; i < d->n; i++)
        if (d->total[i] > cap) d->total[i] = cap;
}

uint32_t coop_ledger_hit(CoopLedger *l, CoopObjectId id, uint32_t amount, uint64_t now) {
    clock_of(l, now);
    const uint64_t self = l->session[l->self];
    if (!l->area || !self || !id_ok(id)) return 0;
    const uint32_t gen = coop_ledger_gen(l, id);
    if (gen > COOP_LEDGER_GEN_MAX) return 0;
    CoopLedgerDamage *d = dmg_get(l, l->area, id, gen);
    const int slot = d ? slot_of(d, self, 1) : -1;
    if (slot < 0) return 0;
    uint64_t t = (uint64_t)d->total[slot] + amount;
    if (t > d->cap) t = d->cap;
    d->total[slot] = (uint32_t)t;
    return d->total[slot];
}

static const CoopLedgerDamage *dmg_live(const CoopLedger *l, CoopObjectId id) {
    const CoopLedgerDamage *d = l->area ? dmg_find(l, l->area, id) : NULL;
    return d && d->gen == coop_ledger_gen(l, id) ? d : NULL;
}

uint32_t coop_ledger_total(const CoopLedger *l, CoopObjectId id) {
    const CoopLedgerDamage *d = dmg_live(l, id);
    uint64_t sum = 0;
    for (unsigned i = 0; d && i < d->n; i++) sum += d->total[i];
    return sum > UINT32_MAX ? UINT32_MAX : (uint32_t)sum;
}

uint32_t coop_ledger_player_total(const CoopLedger *l, CoopObjectId id, uint64_t session) {
    const CoopLedgerDamage *d = dmg_live(l, id);
    for (unsigned i = 0; d && i < d->n; i++)
        if (d->session[i] == session) return d->total[i];
    return 0;
}

uint32_t coop_ledger_life_cap(const CoopLedger *l, CoopObjectId id, uint32_t max_life) {
    const uint32_t sum = coop_ledger_total(l, id);
    return sum >= max_life ? 0 : max_life - sum;
}

size_t coop_ledger_seed_pack(const CoopLedger *l, CoopObjectId id, unsigned pct, uint8_t *out, size_t cap) {
    const CoopLedgerDamage *d = dmg_live(l, id);
    CoopLedgerSeedMsg m;
    memset(&m, 0, sizeof m);
    if (!d || !d->n || pct < COOP_LEDGER_PCT_MIN || pct > COOP_LEDGER_PCT_MAX) return 0;
    m.area = d->area, m.id = d->id, m.gen = d->gen, m.pct = (uint16_t)pct, m.n = d->n;
    for (unsigned i = 0; i < d->n; i++) m.e[i].session = d->session[i], m.e[i].total = d->total[i];
    return coop_ledger_seed_msg_pack(out, cap, &m);
}

/* A player's total for an enemy rises to `total` (never lowers); the owner is told. 1 when it rose. */
static int raise_total(CoopLedger *l, CoopLedgerDamage *d, uint64_t session, uint32_t total) {
    const int slot = slot_of(d, session, 1);
    if (slot < 0) return l->stats.full++, 0;
    if (total <= d->total[slot]) return 0;
    d->total[slot] = total;
    l->stats.damage_raised++;
    if (l->sink.damage) l->sink.damage(l->sink.user, d->area, d->id, d->gen, d->session[slot], d->total[slot]);
    return 1;
}

/* A total of a life above the next one is held (the kill that makes it next may come after it: events from different members are not ordered). */
static void ahead_hold(CoopLedger *l, const CoopLedgerDamageMsg *m, unsigned i) {
    CoopLedgerAhead *h = NULL;
    for (unsigned k = 0; k < COOP_LEDGER_AHEAD && !h; k++) {
        CoopLedgerAhead *x = &l->ahead[k];
        if (x->used && x->area == m->area && x->id.key == m->id.key && x->id.session == m->id.session && x->gen == m->gen && x->session == m->e[i].session) h = x;
    }
    if (!h) h = &l->ahead[l->ahead_next++ % COOP_LEDGER_AHEAD];   /* full: the oldest is replaced */
    if (h->used && h->area == m->area && h->session == m->e[i].session && h->gen == m->gen && h->total >= m->e[i].total) return;
    h->used = 1, h->area = m->area, h->id = m->id, h->gen = m->gen, h->session = m->e[i].session, h->total = m->e[i].total;
}

/* The kill that makes `gen` the current life of the enemy is recorded: the totals held for that life are merged, those of lives before it dropped. */
static void ahead_release(CoopLedger *l, uint64_t area, CoopObjectId id, uint32_t gen) {
    for (unsigned k = 0; k < COOP_LEDGER_AHEAD; k++) {
        CoopLedgerAhead *h = &l->ahead[k];
        if (!h->used || h->area != area || h->id.key != id.key || h->id.session != id.session || h->gen > gen) continue;
        h->used = 0;
        if (h->gen < gen || area != l->area) continue;
        CoopLedgerDamage *d = dmg_get(l, area, id, gen);
        if (d && h->total <= d->cap) raise_total(l, d, h->session, h->total);
    }
}

/* Merge a DAMAGE message into the table: only the current generation counts (one above the highest dead); a generation above it waits for
   the kill that would explain it, one at or below it is over. */
static int damage_merge(CoopLedger *l, const CoopLedgerDamageMsg *m) {
    if (!l->area || m->area != l->area) return COOP_LEDGER_IGNORED;
    const uint32_t gen = coop_ledger_gen(l, m->id);
    if (m->gen < gen) return l->stats.obsolete++, COOP_LEDGER_IGNORED;
    if (m->gen > gen) {
        for (unsigned i = 0; i < m->n; i++) ahead_hold(l, m, i);
        return l->stats.ahead++, COOP_LEDGER_IGNORED;
    }
    CoopLedgerDamage *d = dmg_get(l, m->area, m->id, gen);
    if (!d) return COOP_LEDGER_IGNORED;
    for (unsigned i = 0; i < m->n; i++)
        if (m->e[i].total > d->cap) return l->stats.refused++, COOP_LEDGER_REFUSED;   /* more than the whole enemy could have taken */
    int raised = 0;
    for (unsigned i = 0; i < m->n; i++) raised += raise_total(l, d, m->e[i].session, m->e[i].total);
    return raised ? COOP_LEDGER_APPLIED : COOP_LEDGER_IGNORED;
}

int coop_ledger_seed_take(CoopLedger *l, const uint8_t *bytes, size_t n, unsigned *pct_out, uint64_t now) {
    clock_of(l, now);
    CoopLedgerSeedMsg s;
    if (pct_out) *pct_out = 0;
    if (!coop_ledger_seed_msg_parse(bytes, n, &s)) return -1;
    CoopLedgerDamageMsg m;
    memset(&m, 0, sizeof m);
    m.area = s.area, m.id = s.id, m.gen = s.gen, m.n = s.n;
    for (unsigned i = 0; i < s.n; i++) m.e[i].session = s.e[i].session, m.e[i].total = s.e[i].total;
    const uint32_t before = l->stats.damage_raised;
    damage_merge(l, &m);
    if (pct_out) *pct_out = s.pct;
    return (int)(l->stats.damage_raised - before);
}

/* Send this game's own total of each enemy whose total changed, at most every COOP_LEDGER_FLUSH_MS per enemy. The newest total goes, never a queue of
   increments: a total that could not be sent is simply sent later. */
static void flush_damage(CoopLedger *l, uint64_t now) {
    const uint64_t self = l->session[l->self];
    if (!self || !l->area || !l->sink.send) return;
    for (unsigned i = 0; i < COOP_LEDGER_OBJECTS; i++) {
        CoopLedgerDamage *d = &l->d[i];
        if (!d->used || d->area != l->area || (d->sent_ms && now - d->sent_ms < COOP_LEDGER_FLUSH_MS)) continue;
        const int slot = slot_of(d, self, 0);
        if (slot < 0 || d->total[slot] <= d->sent_total) continue;
        CoopLedgerDamageMsg m;
        uint8_t buf[COOP_LEDGER_DAMAGE_HEAD + 12];
        memset(&m, 0, sizeof m);
        m.area = d->area, m.id = d->id, m.gen = d->gen, m.n = 1, m.e[0].session = self, m.e[0].total = d->total[slot];
        const size_t len = coop_ledger_damage_pack(buf, sizeof buf, &m);
        if (len && l->sink.send(l->sink.user, 0, d->area, 1, buf, len)) d->sent_total = d->total[slot], d->sent_ms = now;
    }
}

/* ---- messages */

static int recv_damage(CoopLedger *l, int from, const uint8_t *bytes, size_t n) {
    CoopLedgerDamageMsg m;
    if (!coop_ledger_damage_parse(bytes, n, &m)) return l->stats.refused++, COOP_LEDGER_REFUSED;
    for (unsigned i = 0; i < m.n; i++)   /* a player's total comes from that player alone (a hand-over state is the other way in) */
        if (m.e[i].session != l->session[from]) return l->stats.refused++, COOP_LEDGER_REFUSED;
    l->stats.damage_in++;
    return damage_merge(l, &m);
}

static int recv_delta(CoopLedger *l, const uint8_t *bytes, size_t n) {
    CoopLedgerDeltaMsg m;
    if (!coop_ledger_delta_parse(bytes, n, &m)) return l->stats.refused++, COOP_LEDGER_REFUSED;
    CoopLedgerArea *a = area_find(l, m.area);
    if (!a) return l->stats.ignored++, COOP_LEDGER_IGNORED;   /* an area this game does not keep */
    l->stats.delta_in++;
    int fresh = 0;
    for (unsigned i = 0; i < m.n; i++) {
        const int reset = m.kind == COOP_LEDGER_RESET;   /* an abandoned generation is an entry of the kill set, flagged */
        const int r = set_put(l, a, reset ? COOP_LEDGER_KILL : m.kind, m.e[i].id, reset ? m.e[i].value | ABANDONED : m.e[i].value);
        if (r != PUT_NEW && r != PUT_RAISED) continue;
        fresh++, l->stats.delta_new++;
        if (l->sink.set) l->sink.set(l->sink.user, a->area, m.kind, m.e[i].id, m.e[i].value);
    }
    return fresh ? COOP_LEDGER_APPLIED : COOP_LEDGER_IGNORED;
}

/* The SET of this area's sets (what the ask names), built in the scratch buffer; empty when the asker already holds exactly this. */
static size_t build_set(CoopLedger *l, const CoopLedgerArea *a, int kinds, int empty) {
    uint8_t *w = l->scratch;
    const unsigned nb = !empty && (kinds & COOP_LEDGER_BREAK) ? a->nb : 0, nk = !empty && (kinds & COOP_LEDGER_KILL) ? a->nk : 0;
    put8(&w, COOP_LEDGER_VERSION), put8(&w, COOP_LEDGER_SET), put64(&w, a->area), put16(&w, nb), put16(&w, nk);
    for (unsigned i = 0; i < nb; i++) putid(&w, a->b[i].id), put32(&w, a->b[i].value);
    for (unsigned i = 0; i < nk; i++) putid(&w, a->k[i].id), put32(&w, a->k[i].value);
    return (size_t)(w - l->scratch);
}

static int recv_set_ask(CoopLedger *l, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    CoopLedgerSetAsk m;
    if (!coop_ledger_set_ask_parse(bytes, n, &m)) return l->stats.refused++, COOP_LEDGER_REFUSED;
    l->stats.asks_in++;
    CoopLedgerArea *a = l->area && m.area == l->area ? area_find(l, m.area) : NULL;
    if (!a || (l->answered_ms[from] && now - l->answered_ms[from] < COOP_LEDGER_ANSWER_MS)) return COOP_LEDGER_IGNORED;
    const int same = digest_of(a, m.kinds) == m.digest && (!(m.kinds & COOP_LEDGER_BREAK) || m.breaks == a->nb) &&
                     (!(m.kinds & COOP_LEDGER_KILL) || m.kills == a->nk);
    const size_t len = build_set(l, a, m.kinds, same);
    if (!l->sink.send || !l->sink.send(l->sink.user, from, a->area, 1, l->scratch, len)) return COOP_LEDGER_IGNORED;   /* no room: the asker asks again */
    l->answered_ms[from] = now;
    l->stats.answers++;
    return COOP_LEDGER_APPLIED;
}

static int recv_set(CoopLedger *l, int from, const uint8_t *bytes, size_t n) {
    CoopLedgerSetHead h;
    if (!coop_ledger_set_head(bytes, n, &h)) return l->stats.refused++, COOP_LEDGER_REFUSED;
    /* Only the answer to this game's own ask, from a member it asked: nothing unasked is bulk-merged. */
    CoopLedgerArea *a = l->ask_state == ASK_ASKING && (l->ask_to >> from & 1) && h.area == l->area ? area_find(l, h.area) : NULL;
    if (!a) return l->stats.ignored++, COOP_LEDGER_IGNORED;
    l->stats.set_in++;
    Rd r = {bytes + COOP_LEDGER_SET_HEAD, n - COOP_LEDGER_SET_HEAD, 0};
    int fresh = 0;
    for (unsigned i = 0; i < (unsigned)h.breaks + h.kills; i++) {
        const int kind = i < h.breaks ? COOP_LEDGER_BREAK : COOP_LEDGER_KILL;
        const CoopObjectId id = rdid(&r);
        const uint32_t value = rd32(&r);
        const int p = set_put(l, a, kind, id, value);
        if (p != PUT_NEW && p != PUT_RAISED) continue;
        fresh++, l->stats.set_new++;
        if (l->sink.set) l->sink.set(l->sink.user, a->area, kind == COOP_LEDGER_KILL && (value & ABANDONED) ? COOP_LEDGER_RESET : kind, id, gen_part(value));
    }
    l->ask_state = ASK_DONE, l->sync_ms = l->now;
    return fresh ? COOP_LEDGER_APPLIED : COOP_LEDGER_IGNORED;
}

int coop_ledger_receive(CoopLedger *l, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    now = clock_of(l, now);
    const int type = coop_ledger_type(bytes, n);
    if (!accepted(l, from) || !type || type == COOP_LEDGER_MADE_ASK || type == COOP_LEDGER_SEED) return l->stats.refused++, COOP_LEDGER_REFUSED;
    if (!l->area) return COOP_LEDGER_IGNORED;
    switch (type) {
    case COOP_LEDGER_DAMAGE: return recv_damage(l, from, bytes, n);
    case COOP_LEDGER_DELTA: return recv_delta(l, bytes, n);
    case COOP_LEDGER_SET_ASK: return recv_set_ask(l, from, bytes, n, now);
    default: return recv_set(l, from, bytes, n);
    }
}

/* ---- time */

static int send_ask(CoopLedger *l, int member, int attempt) {
    CoopLedgerArea *a = area_find(l, l->area);
    if (!a || !l->sink.send) return 0;
    CoopLedgerSetAsk m;
    uint8_t buf[COOP_LEDGER_SET_ASK_BYTES];
    memset(&m, 0, sizeof m);
    m.area = a->area, m.kinds = COOP_LEDGER_BREAK | COOP_LEDGER_KILL, m.attempt = (uint8_t)attempt, m.breaks = a->nb, m.kills = a->nk;
    m.digest = digest_of(a, m.kinds);
    const size_t len = coop_ledger_set_ask_pack(buf, sizeof buf, &m);
    return len && l->sink.send(l->sink.user, member, a->area, 1, buf, len);
}

void coop_ledger_tick(CoopLedger *l, uint64_t now, uint32_t area_members, int lead) {
    now = clock_of(l, now);
    CoopLedgerArea *a = l->area ? area_find(l, l->area) : NULL;
    if (!a) return;
    a->seen_ms = now;
    area_members &= ~(1u << l->self);
    for (int m = 1; m <= COOP_LEDGER_MEMBERS; m++)
        if (!accepted(l, m)) area_members &= ~(1u << m);
    flush_sets(l);
    flush_damage(l, now);
    /* The newcomer's ask: the lead of the area answers attempt 0; if nothing came in a second, everyone in the area is asked, up to
       COOP_LEDGER_ASK_TRIES times; a game that finds nobody within COOP_LEDGER_WAIT_MS is alone and the others will ask it. Once settled,
       every COOP_LEDGER_SYNC_MS one member (in turn) is asked the same way: its answer is an empty SET when the sets are the same. */
    if (l->ask_state == ASK_WANT) {
        if (area_members) {
            const int to_lead = lead >= 1 && lead <= COOP_LEDGER_MEMBERS && (area_members >> lead & 1);
            if (send_ask(l, to_lead ? lead : 0, 0)) {
                l->ask_to = to_lead ? 1u << lead : area_members;
                l->ask_state = ASK_ASKING, l->ask_tries = 1, l->ask_ms = now, l->ask_sync = 0;
                l->stats.asked++;
            }
        } else if (now - l->ask_since >= COOP_LEDGER_WAIT_MS) {
            l->ask_state = ASK_DONE, l->sync_ms = now;
        }
    } else if (l->ask_state == ASK_ASKING && now - l->ask_ms >= COOP_LEDGER_RETRY_MS) {
        if (l->ask_sync || l->ask_tries >= COOP_LEDGER_ASK_TRIES) {   /* (a check that got no answer is not a failure: the next one is in 5 s) */
            if (!l->ask_sync) l->stats.ask_failed++;
            l->ask_state = ASK_DONE, l->sync_ms = now;
        } else if (area_members && send_ask(l, 0, l->ask_tries)) {
            l->ask_to = area_members;
            l->ask_tries++, l->ask_ms = now;
            l->stats.asked++;
        }
    } else if (l->ask_state == ASK_DONE && area_members && now - l->sync_ms >= COOP_LEDGER_SYNC_MS) {
        int target = 0;
        for (int k = 1; k <= COOP_LEDGER_MEMBERS && !target; k++) {
            const int m = (l->sync_last + k - 1) % COOP_LEDGER_MEMBERS + 1;
            if (area_members >> m & 1) target = m;
        }
        if (target && send_ask(l, target, 0)) {
            l->ask_to = 1u << target, l->ask_state = ASK_ASKING, l->ask_tries = 1, l->ask_ms = now, l->ask_sync = 1;
            l->sync_last = target, l->stats.synced++;
        }
    }
}

/* ---- made objects seen */

int coop_ledger_made(CoopLedger *l, CoopObjectId id, int from, uint64_t now, CoopMadeGap *gap) {
    now = clock_of(l, now);
    if (gap) gap->from = gap->to = 0;
    if (!accepted(l, from) || !id.session || id.session != l->session[from] || !id.key || id.key > COOP_MADE_MAX) return l->stats.refused++, COOP_MADE_BAD;
    CoopLedgerMaker *m = NULL, *spare = NULL;
    for (unsigned i = 0; i < COOP_LEDGER_MAKERS; i++) {
        CoopLedgerMaker *x = &l->made[i];
        if (x->used && x->session == id.session) { m = x; break; }
        if (!x->used) { if (!spare || spare->used) spare = x; }
        else if (!spare || (spare->used && x->seen_ms < spare->seen_ms)) spare = x;
    }
    const uint32_t n = (uint32_t)id.key;
    if (!m) {   /* the first counter seen from this session is its base */
        m = spare;
        memset(m, 0, sizeof *m);
        m->used = 1, m->session = id.session, m->first = m->high = n, m->bits = 1, m->seen_ms = now;
        l->stats.made_new++;
        return COOP_MADE_NEW;
    }
    m->seen_ms = now;
    if (n == m->high) return l->stats.made_dup++, COOP_MADE_DUP;
    if (n > m->high) {
        const uint32_t d = n - m->high;
        if (d == 1) {
            m->bits = m->bits << 1 | 1, m->high = n;
            l->stats.made_new++;
            return COOP_MADE_NEW;
        }
        /* counters that slide out of the window while still missing are lost for good; so are skipped ones that never fit */
        for (unsigned i = 0; i < 64; i++)
            if (i + d >= 64 && i <= m->high && !(m->bits >> i & 1) && (uint64_t)m->high - i >= m->first) l->stats.made_lost++;
        if (d - 1 > 63) l->stats.made_lost += d - 1 - 63;
        if (gap) gap->from = m->high + 1, gap->to = n - 1;
        m->bits = d >= 64 ? 1 : m->bits << d | 1, m->high = n;
        l->stats.made_gap++;
        return COOP_MADE_GAP;
    }
    const uint32_t off = m->high - n;
    if (off >= 64) return l->stats.made_old++, COOP_MADE_OLD;
    if (m->bits >> off & 1) return l->stats.made_dup++, COOP_MADE_DUP;
    m->bits |= 1ull << off;
    if (n < m->first) m->first = n;
    l->stats.made_late++;
    return COOP_MADE_LATE;
}

unsigned coop_ledger_made_missing(const CoopLedger *l, uint64_t session, uint32_t *counters, unsigned cap) {
    unsigned n = 0;
    for (unsigned i = 0; i < COOP_LEDGER_MAKERS; i++) {
        const CoopLedgerMaker *m = &l->made[i];
        if (!m->used || m->session != session) continue;
        for (int off = 63; off >= 0 && n < cap; off--) {
            const uint64_t c = (uint64_t)m->high - (uint64_t)off;
            if (c < m->first || c > m->high || (m->bits >> off & 1)) continue;
            if (counters) counters[n] = (uint32_t)c;
            n++;
        }
    }
    return n;
}
