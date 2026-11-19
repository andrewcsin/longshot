/* (longshot) Peer owner election for the shared world: see coop_owner.h for the rules and docs/coop.md for the consent boundary.
   Game-free: no allocation, no socket, no guest memory.

   Adapted from daurosk/oot-remake-multiplayer server/session.cpp (ownership, hand-over, fight lock) and docs/objects.md at 866b2b86, used
   with the author's permission. Neither file has a notice of its own: they come from his project, which is licensed under the GPL version
   3 (its LICENSE file) and whose other files are marked GPL-3.0-or-later. Taken: the thresholds of the hand-over rule (30 m, 10 m, 40 m,
   20 m, 3 s hold, 5 s between changes, 12 s and 60 s fight locks, a chase of 500 ms, an answer in 500 ms) and the sequence owner, epoch,
   ask, state, claim. None of their code is copied: their server decides, this is a peer design (an owner is a function of what every peer
   has) written from the description, with the consent rules of this co-op line. */
#include "coop_owner.h"

#include <math.h>
#include <string.h>

typedef CoopOwnerObject Obj;
typedef CoopOwnerMember Mem;

enum { COOP_OWNER_EPOCH_MAX = 1 << 30, COOP_OWNER_EPOCH_JUMP = 1024 };
enum { CL_FORGED = -3, CL_OTHER = -2, CL_STALE = -1, CL_SAME = 0, CL_TAKEN = 1 };

/* ---- bytes */

static void put8(uint8_t **p, unsigned v) { *(*p)++ = (uint8_t)v; }
static void put32(uint8_t **p, uint32_t v) { for (int i = 0; i < 4; i++) *(*p)++ = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t **p, uint64_t v) { for (int i = 0; i < 8; i++) *(*p)++ = (uint8_t)(v >> (8 * i)); }
static void putid(uint8_t **p, CoopObjectId id) { put64(p, id.session), put64(p, id.key); }
typedef struct { const uint8_t *p; size_t n; int bad; } Rd;
static uint8_t rd8(Rd *r) { if (!r->n) { r->bad = 1; return 0; } r->n--; return *r->p++; }
static uint32_t rd32(Rd *r) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (uint32_t)rd8(r) << (8 * i); return v; }
static uint64_t rd64(Rd *r) { uint64_t v = 0; for (int i = 0; i < 8; i++) v |= (uint64_t)rd8(r) << (8 * i); return v; }
static CoopObjectId rdid(Rd *r) { CoopObjectId id; id.session = rd64(r), id.key = rd64(r); return id; }
static int head_ok(Rd *r, int type) { return rd8(r) == COOP_OWNER_VERSION && rd8(r) == (unsigned)type; }
static int id_ok(CoopObjectId id) { return id.key != 0; }
static int epoch_ok(uint32_t e) { return e >= 1 && e <= COOP_OWNER_EPOCH_MAX; }

int coop_owner_type(const uint8_t *bytes, size_t n) {
    if (!bytes || n < 2 || bytes[0] != COOP_OWNER_VERSION) return 0;
    return bytes[1] >= COOP_OWNER_PRESENT && bytes[1] <= COOP_OWNER_OWNERS ? bytes[1] : 0;
}

uint64_t coop_owner_area_token(const char *name) {
    uint64_t h = 14695981039346656037ull;
    for (const unsigned char *s = (const unsigned char *)(name ? name : ""); *s; s++) h = (h ^ *s) * 1099511628211ull;
    return h ? h : 1;
}

static int present_ok(const CoopOwnerPresent *p) {
    if (!p->seq || !p->area || p->n > COOP_OWNER_PRESENT_MAX || (p->status & ~COOP_OWNER_ST_ALL)) return 0;
    for (unsigned i = 0; i < p->n; i++)
        if (!id_ok(p->e[i].id) || (p->e[i].flags & ~COOP_OBJ_FLAGS)) return 0;
    return 1;
}

size_t coop_owner_present_pack(uint8_t *out, size_t cap, const CoopOwnerPresent *p) {
    if (!out || !p || !present_ok(p)) return 0;
    const size_t need = COOP_OWNER_PRESENT_HEAD + 17u * p->n;
    if (cap < need) return 0;
    uint8_t *w = out;
    put8(&w, COOP_OWNER_VERSION), put8(&w, COOP_OWNER_PRESENT), put32(&w, p->seq), put64(&w, p->area);
    put8(&w, p->status), put8(&w, p->n);
    for (unsigned i = 0; i < p->n; i++) putid(&w, p->e[i].id), put8(&w, p->e[i].flags);
    return (size_t)(w - out);
}

int coop_owner_present_parse(const uint8_t *bytes, size_t n, CoopOwnerPresent *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopOwnerPresent p;
    memset(&p, 0, sizeof p);
    if (!head_ok(&r, COOP_OWNER_PRESENT)) return 0;
    p.seq = rd32(&r), p.area = rd64(&r), p.status = rd8(&r), p.n = rd8(&r);
    if (r.bad || p.n > COOP_OWNER_PRESENT_MAX) return 0;
    for (unsigned i = 0; i < p.n; i++) p.e[i].id = rdid(&r), p.e[i].flags = rd8(&r);
    if (r.bad || r.n || !present_ok(&p)) return 0;
    *out = p;
    return 1;
}

static int ctl_ok(const CoopOwnerCtl *c) {
    if (!c->area || !id_ok(c->id) || !epoch_ok(c->epoch)) return 0;
    switch (c->type) {
    case COOP_OWNER_CLAIM: return c->arg <= COOP_CLAIM_FLOOR;
    case COOP_OWNER_ACK: return c->arg <= 1;
    case COOP_OWNER_RELEASE: case COOP_OWNER_ASK: return c->arg == 0;
    default: return 0;
    }
}

size_t coop_owner_ctl_pack(uint8_t *out, size_t cap, const CoopOwnerCtl *c) {
    if (!out || !c || !ctl_ok(c) || cap < COOP_OWNER_CTL_BYTES) return 0;
    uint8_t *w = out;
    put8(&w, COOP_OWNER_VERSION), put8(&w, c->type), put64(&w, c->area), putid(&w, c->id), put32(&w, c->epoch), put8(&w, c->arg);
    return (size_t)(w - out);
}

int coop_owner_ctl_parse(const uint8_t *bytes, size_t n, CoopOwnerCtl *out) {
    if (!bytes || !out || n < 2 || bytes[0] != COOP_OWNER_VERSION) return 0;
    Rd r = {bytes, n, 0};
    CoopOwnerCtl c;
    memset(&c, 0, sizeof c);
    rd8(&r);
    c.type = rd8(&r), c.area = rd64(&r), c.id = rdid(&r), c.epoch = rd32(&r), c.arg = rd8(&r);
    if (r.bad || r.n || !ctl_ok(&c)) return 0;
    *out = c;
    return 1;
}

static int state_ok(const CoopOwnerState *s) {
    return s->area && id_ok(s->id) && epoch_ok(s->epoch) && s->refused <= 1 && s->n <= COOP_OWNER_STATE_MAX && !(s->refused && s->n);
}

size_t coop_owner_state_pack(uint8_t *out, size_t cap, const CoopOwnerState *s) {
    if (!out || !s || !state_ok(s) || cap < COOP_OWNER_STATE_HEAD + (size_t)s->n) return 0;
    uint8_t *w = out;
    put8(&w, COOP_OWNER_VERSION), put8(&w, COOP_OWNER_STATE), put64(&w, s->area), putid(&w, s->id), put32(&w, s->epoch);
    put8(&w, s->refused), put8(&w, s->n);
    if (s->n) memcpy(w, s->state, s->n), w += s->n;
    return (size_t)(w - out);
}

int coop_owner_state_parse(const uint8_t *bytes, size_t n, CoopOwnerState *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopOwnerState s;
    memset(&s, 0, sizeof s);
    if (!head_ok(&r, COOP_OWNER_STATE)) return 0;
    s.area = rd64(&r), s.id = rdid(&r), s.epoch = rd32(&r), s.refused = rd8(&r), s.n = rd8(&r);
    if (r.bad || s.n > COOP_OWNER_STATE_MAX || r.n != s.n) return 0;
    if (s.n) memcpy(s.state, r.p, s.n);
    if (!state_ok(&s)) return 0;
    *out = s;
    return 1;
}

static int owners_ok(const CoopOwnerOwners *o) {
    if (!o->area || !o->n || o->n > COOP_OWNER_OWNERS_MAX) return 0;
    for (unsigned i = 0; i < o->n; i++)
        if (!id_ok(o->e[i].id) || !epoch_ok(o->e[i].epoch)) return 0;
    return 1;
}

size_t coop_owner_owners_pack(uint8_t *out, size_t cap, const CoopOwnerOwners *o) {
    if (!out || !o || !owners_ok(o) || cap < COOP_OWNER_OWNERS_HEAD + 20u * o->n) return 0;
    uint8_t *w = out;
    put8(&w, COOP_OWNER_VERSION), put8(&w, COOP_OWNER_OWNERS), put64(&w, o->area), put8(&w, o->n);
    for (unsigned i = 0; i < o->n; i++) putid(&w, o->e[i].id), put32(&w, o->e[i].epoch);
    return (size_t)(w - out);
}

int coop_owner_owners_parse(const uint8_t *bytes, size_t n, CoopOwnerOwners *out) {
    if (!bytes || !out) return 0;
    Rd r = {bytes, n, 0};
    CoopOwnerOwners o;
    memset(&o, 0, sizeof o);
    if (!head_ok(&r, COOP_OWNER_OWNERS)) return 0;
    o.area = rd64(&r), o.n = rd8(&r);
    if (r.bad || o.n > COOP_OWNER_OWNERS_MAX) return 0;
    for (unsigned i = 0; i < o.n; i++) o.e[i].id = rdid(&r), o.e[i].epoch = rd32(&r);
    if (r.bad || r.n || !owners_ok(&o)) return 0;
    *out = o;
    return 1;
}

/* ---- what the engine knows */

static uint64_t clock_of(CoopOwner *o, uint64_t now) {
    if (!now) now = 1;
    if (now < o->now) now = o->now;
    return o->now = now;
}

static uint64_t self_area(const CoopOwner *o) { return o->m[o->self].area; }
static int accepted(const CoopOwner *o, int m) { return m == o->self ? o->m[m].session != 0 : o->m[m].accepted; }

static int listed(const CoopOwner *o, const Obj *b, int m, uint64_t now) {
    const uint64_t at = b->listed_ms[m];
    return at && now - at < (uint64_t)(m == o->self ? COOP_OWNER_SELF_TTL_MS : COOP_OWNER_LIST_TTL_MS);
}

/* a member that may own b: accepted, in b's area, not loading, paused, dead or downed, and listing it now */
static int fit(const CoopOwner *o, const Obj *b, int m, uint64_t now) {
    const Mem *x = &o->m[m];
    return accepted(o, m) && x->area == b->area && !x->status && listed(o, b, m, now);
}

/* a member that may be elected: fit, not the silent owner being replaced, and its copy is ready */
static int eligible(const CoopOwner *o, const Obj *b, int m, uint64_t now) {
    return m != b->excluded && fit(o, b, m, now) && !(b->flags[m] & COOP_OBJ_UNREADY);
}

static int before(const CoopOwner *o, int a, int b) {
    const uint64_t x = o->m[a].session, y = o->m[b].session;
    return x < y || (x == y && a < b);
}

/* how many eligible members come before `who` in the order lowest session, then lowest member; -1 when who is not eligible */
static int rank_of(const CoopOwner *o, const Obj *b, int who, uint64_t now) {
    if (!eligible(o, b, who, now)) return -1;
    int rank = 0;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++)
        if (m != who && eligible(o, b, m, now) && before(o, m, who)) rank++;
    return rank;
}

static int any_fresh(const CoopOwner *o, const Obj *b, uint64_t now) {
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++)
        if (listed(o, b, m, now)) return 1;
    return 0;
}

static Obj *find(CoopOwner *o, uint64_t area, CoopObjectId id) {
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) {
        Obj *b = &o->o[i];
        if (b->used && b->area == area && b->id.key == id.key && b->id.session == id.session) return b;
    }
    return NULL;
}

static unsigned listed_by(const CoopOwner *o, int m, uint64_t now) {
    unsigned n = 0;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++)
        if (o->o[i].used && listed(o, &o->o[i], m, now)) n++;
    return n;
}

static Obj *make(CoopOwner *o, uint64_t area, CoopObjectId id, int by, uint64_t now) {
    if (listed_by(o, by, now) >= COOP_OWNER_LIST_CAP) return o->stats.full++, NULL;
    for (int pass = 0; pass < 2; pass++) {
        for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) {
            Obj *b = &o->o[i];
            if (b->used) continue;
            memset(b, 0, sizeof *b);
            b->used = 1, b->id = id, b->area = area, b->first_ms = now;
            return b;
        }
        /* full: a record with no owner that nobody lists any more is garbage */
        for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++)
            if (!o->o[i].owner && !any_fresh(o, &o->o[i], now)) memset(&o->o[i], 0, sizeof o->o[i]);
    }
    return o->stats.full++, NULL;
}

/* ---- sending */

static void send_raw(CoopOwner *o, int member, int reliable, const uint8_t *bytes, size_t n) {
    if (n && o->sink.send) o->sink.send(o->sink.user, member, reliable, bytes, n);
}

static void send_ctl(CoopOwner *o, int member, const CoopOwnerCtl *c) {
    uint8_t buf[COOP_OWNER_CTL_BYTES];
    send_raw(o, member, 1, buf, coop_owner_ctl_pack(buf, sizeof buf, c));
}

/* to every accepted member known to be in the area (reliable events cost a copy each: the others have no use for them) */
static void send_area(CoopOwner *o, uint64_t area, const CoopOwnerCtl *c) {
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++)
        if (m != o->self && o->m[m].accepted && o->m[m].area == area) send_ctl(o, m, c);
}

static void send_refusal(CoopOwner *o, int member, const Obj *b, uint32_t epoch) {
    CoopOwnerState s;
    uint8_t buf[COOP_OWNER_STATE_HEAD];
    memset(&s, 0, sizeof s);
    s.area = b->area, s.id = b->id, s.epoch = epoch, s.refused = 1;
    send_raw(o, member, 1, buf, coop_owner_state_pack(buf, sizeof buf, &s));
}

static void emit(CoopOwner *o, int type, const Obj *b, int member, const uint8_t *state, size_t state_n) {
    if (!o->sink.event) return;
    CoopOwnerEvent e;
    memset(&e, 0, sizeof e);
    e.type = type, e.id = b->id, e.area = b->area, e.member = member, e.epoch = b->epoch, e.state = state, e.state_n = state_n;
    o->sink.event(o->sink.user, &e);
}

/* ---- owners */

static int maker_is(const CoopOwner *o, const Obj *b, int m) { return b->id.session && o->m[m].session == b->id.session; }

/* The claim (epoch, member) against the one kept. Higher epoch wins; the same epoch goes to the lower member; at epoch 1 a made
   object's maker holds it against a member that elected itself before the maker's claim arrived. */
static int beats(const CoopOwner *o, const Obj *b, int member, uint32_t epoch) {
    if (epoch > b->epoch) return 1;
    if (epoch < b->epoch || !b->owner || member == b->owner) return 0;
    if (epoch == 1) {
        if (maker_is(o, b, b->owner)) return 0;
        if (maker_is(o, b, member)) return 1;
    }
    return member < b->owner;
}

static void set_owner(CoopOwner *o, Obj *b, int member, uint32_t epoch, uint64_t now, const uint8_t *state, size_t state_n) {
    const int prev = b->owner;
    b->owner = (uint8_t)member, b->epoch = epoch, b->heard_ms = now, b->changed_ms = now;
    b->excluded = 0, b->vacant_ms = 0, b->ask_to = 0, b->give_to = 0, b->better_since_ms = 0;
    if (member == o->self) emit(o, COOP_OWNER_EV_GAINED, b, member, state, state_n);
    else if (prev == o->self) emit(o, COOP_OWNER_EV_LOST, b, member, NULL, 0);
    else emit(o, COOP_OWNER_EV_CHANGED, b, member, NULL, 0);
}

/* No owner any more. A game that gave it up says so; `since` is when the vacancy began (an owner's silence began before we noticed). */
static void vacate(CoopOwner *o, Obj *b, uint64_t now, uint64_t since, int excluded) {
    const int prev = b->owner;
    if (!prev) return;
    b->owner = 0, b->vacant_ms = since ? since : now, b->excluded = (uint8_t)excluded, b->ask_to = 0, b->give_to = 0;
    if (prev == o->self) {
        CoopOwnerCtl c = {COOP_OWNER_RELEASE, b->area, b->id, b->epoch, 0};
        send_area(o, b->area, &c);
        emit(o, COOP_OWNER_EV_LOST, b, 0, NULL, 0);
    } else {
        emit(o, COOP_OWNER_EV_CHANGED, b, 0, NULL, 0);
    }
}

static void claim_self(CoopOwner *o, Obj *b, uint64_t now, int reason, const uint8_t *state, size_t state_n) {
    if (b->epoch >= COOP_OWNER_EPOCH_MAX) return;   /* an exhausted epoch never wraps */
    set_owner(o, b, o->self, b->epoch + 1, now, state, state_n);
    o->stats.claims[reason]++;
    CoopOwnerCtl c = {COOP_OWNER_CLAIM, b->area, b->id, b->epoch, (uint8_t)reason};
    send_area(o, b->area, &c);
}

static void note_flags(Obj *b, int m, unsigned flags, uint64_t now) {
    unsigned lock = 0;
    if (m == b->owner ? (flags & (COOP_OBJ_FIGHTING | COOP_OBJ_TARGETING)) : (flags & COOP_OBJ_FIGHTING))
        lock = (flags & COOP_OBJ_BOSS) || (b->owner && (b->flags[b->owner] & COOP_OBJ_BOSS)) ? COOP_OWNER_BOSS_FIGHT_MS : COOP_OWNER_FIGHT_MS;
    if (lock && b->fight_until_ms < now + lock) b->fight_until_ms = now + lock;
}

/* Record that member m lists the object, in the area this game is in (anything else is not tracked). NULL when it cannot. */
static Obj *touch(CoopOwner *o, int m, uint64_t area, CoopObjectId id, unsigned flags, uint64_t now) {
    if (area != self_area(o)) return NULL;
    Obj *b = find(o, area, id);
    if (!b && !(b = make(o, area, id, m, now))) return NULL;
    b->listed_ms[m] = now, b->flags[m] = (uint8_t)flags;
    note_flags(b, m, flags, now);
    return b;
}

/* One claim of owner `from` for an object (a CLAIM, an entry of OWNERS, a sample of the owner's batch). live: the claim comes with the
   owner's state (a sample or a CLAIM), so it proves the owner is still sending; an OWNERS entry is an answer to a list and does not. */
static int accept_claim(CoopOwner *o, int from, uint64_t area, CoopObjectId id, uint32_t epoch, unsigned flags, int live, uint64_t now) {
    Mem *m = &o->m[from];
    if (!area || !id_ok(id) || !epoch_ok(epoch) || (m->area && m->area != area)) return CL_FORGED;
    if (area != self_area(o)) return CL_OTHER;
    Obj *b = find(o, area, id);
    if (b && b->epoch && epoch > b->epoch + COOP_OWNER_EPOCH_JUMP) return CL_FORGED;   /* a jump no hand-over history explains */
    if (!(b = touch(o, from, area, id, flags, now))) return CL_OTHER;
    if (!m->area) m->area = area;   /* a member that claims here is here until its next list says otherwise */
    if (b->owner == from && b->epoch == epoch) {
        if (live) b->heard_ms = now;
        return CL_SAME;
    }
    if (live && !b->owner && b->excluded == from && b->epoch == epoch) {   /* the silent owner came back before anyone took over */
        set_owner(o, b, from, epoch, now, NULL, 0);
        return CL_TAKEN;
    }
    if (!beats(o, b, from, epoch)) return CL_STALE;
    set_owner(o, b, from, epoch, now, NULL, 0);
    o->stats.taken++;
    return CL_TAKEN;
}

/* A stale claimer is told so, not more than every COOP_OWNER_REASSERT_MS for the object. The owner tells it the winning claim (REASSERT).
   A game with no owner for the object (it dropped the owner on its own judgment: silent, no longer fit by what a list said, consent taken
   back and given again; or the last owner released it) keeps that epoch as a floor so that a late message of an owner that is gone cannot
   bring it back, and tells it as the floor (FLOOR): the claimer may be the owner there really is, and a copy that is not ready, which
   cannot be elected, would otherwise never have an owner again (found by the fuzz harness: a game that forgot the record, by leaving the
   area, claims epoch 1 again below the floor; two claims at one epoch of which one never reached a game). Only for a claimer that is
   fit as far as this game can tell: one that a list says is loading is not the one to hear it, or it would be told, claim above, and be
   dropped again for as long as the list says so. */
static void reassert(CoopOwner *o, Obj *b, int to, uint64_t now) {
    const int winner = b->owner == o->self;
    if (!winner && (b->owner || !fit(o, b, to, now))) return;
    if (b->reassert_ms && now - b->reassert_ms < COOP_OWNER_REASSERT_MS) return;
    b->reassert_ms = now;
    o->stats.reasserts++;
    CoopOwnerCtl c = {COOP_OWNER_CLAIM, b->area, b->id, b->epoch, winner ? COOP_CLAIM_REASSERT : COOP_CLAIM_FLOOR};
    send_ctl(o, to, &c);
}

/* The floor notice of a game that refused this game's claim: when this game is the owner at that epoch or below, it claims one above, so
   that the game that cannot take it takes it from the claim. No new owner and no event: the epoch is what the batch carries. */
static int recv_floor(CoopOwner *o, const CoopOwnerCtl *c, uint64_t now) {
    Obj *b = find(o, c->area, c->id);
    if (!b || b->owner != o->self || c->epoch < b->epoch) return COOP_OWNER_IGNORED;   /* (only the owner, only a floor that reaches its epoch) */
    if (c->epoch > b->epoch + COOP_OWNER_EPOCH_JUMP) return o->stats.refused++, COOP_OWNER_REFUSED;   /* a jump no hand-over history explains */
    if (b->floor_ms && now - b->floor_ms < COOP_OWNER_REASSERT_MS) return COOP_OWNER_IGNORED;
    if (c->epoch >= COOP_OWNER_EPOCH_MAX) return COOP_OWNER_IGNORED;   /* an exhausted epoch never wraps */
    b->floor_ms = now, b->epoch = c->epoch + 1;
    o->stats.reasserts++;
    CoopOwnerCtl claim = {COOP_OWNER_CLAIM, b->area, b->id, b->epoch, COOP_CLAIM_REASSERT};
    send_area(o, b->area, &claim);
    return COOP_OWNER_APPLIED;
}

static int result_of(CoopOwner *o, int r) {
    if (r == CL_FORGED) return o->stats.refused++, COOP_OWNER_REFUSED;
    if (r == CL_STALE) o->stats.stale++;
    return r == CL_TAKEN || r == CL_SAME ? COOP_OWNER_APPLIED : COOP_OWNER_IGNORED;
}

/* ---- the engine's inputs */

void coop_owner_init(CoopOwner *o, int self, const CoopOwnerSink *sink) {
    memset(o, 0, sizeof *o);
    o->self = self >= 1 && self <= COOP_OWNER_MEMBERS ? self : 1;
    if (sink) o->sink = *sink;
}

void coop_owner_resume(CoopOwner *o, uint32_t seq) {
    if (seq > o->seq) o->seq = seq;
}

void coop_owner_recall(CoopOwner *o, int member, uint64_t session, uint64_t area, uint64_t seq_at, uint64_t now) {
    now = clock_of(o, now);
    if (member < 1 || member > COOP_OWNER_MEMBERS || member == o->self) return;
    Mem *x = &o->m[member];
    if (!x->accepted || !session || x->session != session || x->area || x->seq || !area || !seq_at) return;
    if (now - seq_at >= COOP_OWNER_LIST_TTL_MS) return;   /* (a time that has not come wraps, and is refused too) */
    x->area = area, x->seq_at = seq_at;
}

static void drop_listings(CoopOwner *o, int m) {
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) {
        Obj *b = &o->o[i];
        if (!b->used) continue;
        b->listed_ms[m] = 0, b->flags[m] = 0;
        if (b->ask_to == m) b->ask_to = 0;
        if (b->give_to == m) b->give_to = 0;
    }
}

void coop_owner_roster(CoopOwner *o, const uint64_t sessions[COOP_OWNER_MEMBERS + 1], uint32_t accepted_mask, uint64_t now) {
    clock_of(o, now);
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
        Mem *x = &o->m[m];
        const uint64_t session = sessions ? sessions[m] : 0;
        if (m == o->self) {
            x->session = session;
            continue;
        }
        const int acc = session != 0 && (accepted_mask >> m & 1);
        if (x->session != session || (x->accepted && !acc)) {   /* another occupant of the number, or consent taken back */
            x->area = 0, x->status = 0, x->seq = 0, x->seq_at = 0, x->owners_ms = 0;
            drop_listings(o, m);
        }
        x->session = session, x->accepted = (uint8_t)acc;
    }
}

void coop_owner_self(CoopOwner *o, uint64_t area, unsigned status, uint64_t now) {
    now = clock_of(o, now);
    Mem *s = &o->m[o->self];
    status &= COOP_OWNER_ST_ALL;
    if (area != s->area) {
        for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) {   /* an area left: the objects of it are no longer this game's concern */
            Obj *b = &o->o[i];
            if (!b->used) continue;
            if (b->owner == o->self) vacate(o, b, now, now, 0);
            memset(b, 0, sizeof *b);
        }
        s->area = area, o->present_ms = 0, o->dirty = 1;
    }
    if (status != s->status) s->status = (uint8_t)status, o->dirty = 1;
}

int coop_owner_list(CoopOwner *o, CoopObjectId id, unsigned flags, uint64_t now) {
    now = clock_of(o, now);
    const uint64_t area = self_area(o);
    if (!area || !id_ok(id) || (flags & ~COOP_OBJ_FLAGS)) return 0;
    Obj *b = find(o, area, id);
    if (!b && !(b = make(o, area, id, o->self, now))) return 0;
    const int same = listed(o, b, o->self, now) && b->flags[o->self] == flags;
    b->listed_ms[o->self] = now, b->flags[o->self] = (uint8_t)flags;
    note_flags(b, o->self, flags, now);
    if (flags & COOP_OBJ_TARGETING) { if (!b->chase_since_ms) b->chase_since_ms = now; }
    else b->chase_since_ms = 0;
    if (!same) o->dirty = 1;
    return 1;
}

void coop_owner_unlist(CoopOwner *o, CoopObjectId id, uint64_t now) {
    now = clock_of(o, now);
    Obj *b = find(o, self_area(o), id);
    if (!b) return;
    b->listed_ms[o->self] = 0, b->flags[o->self] = 0, b->chase_since_ms = 0, b->better_since_ms = 0;
    if (b->owner == o->self) vacate(o, b, now, now, 0);
    o->dirty = 1;
}

void coop_owner_forget(CoopOwner *o, CoopObjectId id) {
    Obj *b = find(o, self_area(o), id);
    if (b) memset(b, 0, sizeof *b);
}

int coop_owner_made(CoopOwner *o, CoopObjectId id, unsigned flags, uint64_t now) {
    now = clock_of(o, now);
    const Mem *s = &o->m[o->self];
    if (!s->area || !id.session || id.session != s->session || !id_ok(id) || (flags & ~COOP_OBJ_FLAGS) || find(o, s->area, id)) return 0;
    Obj *b = make(o, s->area, id, o->self, now);
    if (!b) return 0;
    b->listed_ms[o->self] = now, b->flags[o->self] = (uint8_t)flags;
    set_owner(o, b, o->self, 1, now, NULL, 0);
    o->stats.claims[COOP_CLAIM_MADE]++;
    CoopOwnerCtl c = {COOP_OWNER_CLAIM, b->area, b->id, 1, COOP_CLAIM_MADE};
    send_area(o, b->area, &c);
    o->dirty = 1;
    return 1;
}

void coop_owner_fight(CoopOwner *o, CoopObjectId id, int boss, uint64_t now) {
    now = clock_of(o, now);
    Obj *b = find(o, self_area(o), id);
    if (!b) return;
    const uint64_t until = now + (boss || (b->owner && (b->flags[b->owner] & COOP_OBJ_BOSS)) ? COOP_OWNER_BOSS_FIGHT_MS : COOP_OWNER_FIGHT_MS);
    if (b->fight_until_ms < until) b->fight_until_ms = until;
}

/* ---- the messages that arrive */

static int recv_present(CoopOwner *o, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    CoopOwnerPresent p;
    if (!coop_owner_present_parse(bytes, n, &p)) return o->stats.refused++, COOP_OWNER_REFUSED;
    Mem *m = &o->m[from];
    /* A list is taken only above the last one taken from this member's session, so a list sent again or recorded earlier changes
       nothing. After COOP_OWNER_QUIET_MS with none taken the next is taken whatever its counter (a forged counter far ahead cannot
       lock a member out for longer than that). */
    if (m->seq && p.seq <= m->seq && now - m->seq_at < COOP_OWNER_QUIET_MS) return o->stats.replays++, COOP_OWNER_IGNORED;
    m->seq = p.seq, m->seq_at = now;
    if (m->area != p.area) m->area = p.area, m->owners_ms = 0, drop_listings(o, from);
    m->status = p.status;
    if (p.area != self_area(o)) return COOP_OWNER_APPLIED;
    CoopOwnerOwners told;
    memset(&told, 0, sizeof told);
    told.area = p.area;
    for (unsigned i = 0; i < p.n; i++) {
        Obj *b = touch(o, from, p.area, p.e[i].id, p.e[i].flags, now);
        if (b && b->owner == o->self && fit(o, b, o->self, now)) told.e[told.n].id = b->id, told.e[told.n].epoch = b->epoch, told.n++;
    }
    /* what this game owns of what the member listed, once a second at most: a newcomer learns the owners without claiming them */
    if (told.n && (!m->owners_ms || now - m->owners_ms >= COOP_OWNER_OWNERS_MS)) {
        uint8_t buf[COOP_OWNER_OWNERS_HEAD + 20 * COOP_OWNER_OWNERS_MAX];
        m->owners_ms = now;
        send_raw(o, from, 0, buf, coop_owner_owners_pack(buf, sizeof buf, &told));
    }
    return COOP_OWNER_APPLIED;
}

static int recv_owners(CoopOwner *o, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    CoopOwnerOwners w;
    if (!coop_owner_owners_parse(bytes, n, &w)) return o->stats.refused++, COOP_OWNER_REFUSED;
    int applied = 0, forged = 0;
    for (unsigned i = 0; i < w.n; i++) {
        const int r = accept_claim(o, from, w.area, w.e[i].id, w.e[i].epoch, 0, 0, now);
        if (r == CL_TAKEN || r == CL_SAME) applied++;
        else if (r == CL_FORGED) forged++;
        else if (r == CL_STALE) {
            o->stats.stale++;
            Obj *b = find(o, w.area, w.e[i].id);
            if (b) reassert(o, b, from, now);
        }
    }
    if (forged && !applied) return o->stats.refused++, COOP_OWNER_REFUSED;
    return applied ? COOP_OWNER_APPLIED : COOP_OWNER_IGNORED;
}

static int recv_ctl(CoopOwner *o, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    CoopOwnerCtl c;
    if (!coop_owner_ctl_parse(bytes, n, &c)) return o->stats.refused++, COOP_OWNER_REFUSED;
    if (c.area != self_area(o)) {   /* another area than this game's: nothing to keep, unless it contradicts what the member said */
        const Mem *m = &o->m[from];
        return m->area && m->area != c.area ? (o->stats.refused++, COOP_OWNER_REFUSED) : COOP_OWNER_IGNORED;
    }
    Obj *b;
    switch (c.type) {
    case COOP_OWNER_CLAIM: {
        if (c.arg == COOP_CLAIM_FLOOR) return recv_floor(o, &c, now);   /* (not a claim) */
        /* Only the maker claims a made object at its making; the sealed session proves who sent it, so anyone else is made up. */
        if (c.arg == COOP_CLAIM_MADE && (c.epoch != 1 || !c.id.session || c.id.session != o->m[from].session))
            return o->stats.refused++, COOP_OWNER_REFUSED;
        const int r = accept_claim(o, from, c.area, c.id, c.epoch, 0, 1, now);
        if (r == CL_STALE && (b = find(o, c.area, c.id))) reassert(o, b, from, now);
        return result_of(o, r);
    }
    case COOP_OWNER_RELEASE:
        b = find(o, c.area, c.id);
        if (!b || b->owner != from || b->epoch != c.epoch) return COOP_OWNER_IGNORED;
        b->listed_ms[from] = 0, b->flags[from] = 0;
        vacate(o, b, now, now, 0);
        return COOP_OWNER_APPLIED;
    case COOP_OWNER_ASK:
        b = find(o, c.area, c.id);
        if (!b || b->owner != o->self) return COOP_OWNER_IGNORED;
        if (b->epoch != c.epoch || !eligible(o, b, from, now) || (b->give_to && b->give_to != from)) {
            o->stats.declines++;
            send_refusal(o, from, b, c.epoch);
            return COOP_OWNER_IGNORED;
        }
        if (b->give_to == from) return COOP_OWNER_IGNORED;   /* the same ask again */
        b->give_to = (uint8_t)from, b->give_epoch = c.epoch, b->give_ms = now;
        emit(o, COOP_OWNER_EV_ASKED, b, from, NULL, 0);
        return COOP_OWNER_APPLIED;
    case COOP_OWNER_ACK:
        b = find(o, c.area, c.id);
        if (!b || b->give_to != from) return COOP_OWNER_IGNORED;
        b->give_to = 0;
        return COOP_OWNER_APPLIED;
    default:
        return o->stats.refused++, COOP_OWNER_REFUSED;
    }
}

static int recv_state(CoopOwner *o, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    CoopOwnerState s;
    if (!coop_owner_state_parse(bytes, n, &s)) return o->stats.refused++, COOP_OWNER_REFUSED;
    Obj *b = find(o, s.area, s.id);
    /* Only the owner this game asked, at the epoch it asked about, can answer: anything else is late, repeated or made up. */
    if (!b || b->ask_to != from || b->owner != from || b->epoch != s.epoch || b->ask_epoch != s.epoch) return COOP_OWNER_IGNORED;
    b->ask_to = 0;
    if (s.refused) {
        b->block_ms = now + COOP_OWNER_COOLDOWN_MS, b->better_since_ms = 0;
        return COOP_OWNER_APPLIED;
    }
    if (!fit(o, b, o->self, now)) return COOP_OWNER_IGNORED;
    claim_self(o, b, now, COOP_CLAIM_HANDOVER, s.state, s.n);
    CoopOwnerCtl ack = {COOP_OWNER_ACK, b->area, b->id, b->epoch, (uint8_t)(b->owner == o->self)};
    send_ctl(o, from, &ack);
    return COOP_OWNER_APPLIED;
}

int coop_owner_receive(CoopOwner *o, int from, const uint8_t *bytes, size_t n, uint64_t now) {
    now = clock_of(o, now);
    const int type = coop_owner_type(bytes, n);
    if (from < 1 || from > COOP_OWNER_MEMBERS || from == o->self || !o->m[from].accepted || !type) return o->stats.refused++, COOP_OWNER_REFUSED;
    if (!self_area(o)) return COOP_OWNER_IGNORED;
    switch (type) {
    case COOP_OWNER_PRESENT: return recv_present(o, from, bytes, n, now);
    case COOP_OWNER_OWNERS: return recv_owners(o, from, bytes, n, now);
    case COOP_OWNER_STATE: return recv_state(o, from, bytes, n, now);
    default: return recv_ctl(o, from, bytes, n, now);
    }
}

int coop_owner_sample(CoopOwner *o, int from, uint64_t area, CoopObjectId id, uint32_t epoch, unsigned flags, uint64_t now) {
    now = clock_of(o, now);
    if (from < 1 || from > COOP_OWNER_MEMBERS || from == o->self || !o->m[from].accepted || (flags & ~COOP_OBJ_FLAGS))
        return o->stats.refused++, COOP_OWNER_REFUSED;
    const int r = accept_claim(o, from, area, id, epoch, flags, 1, now);
    Obj *b;
    if (r == CL_STALE && (b = find(o, area, id))) reassert(o, b, from, now);
    return result_of(o, r);
}

int coop_owner_hint(CoopOwner *o, CoopObjectId id, float mine_m, float owner_m, uint64_t now) {
    now = clock_of(o, now);
    Obj *b = find(o, self_area(o), id);
    if (!b || !b->owner || b->owner == o->self || b->ask_to) return 0;
    if (!fit(o, b, o->self, now) || (b->flags[o->self] & COOP_OBJ_UNREADY) || !fit(o, b, b->owner, now)) return b->better_since_ms = 0;
    if (now < b->block_ms || (b->changed_ms && now - b->changed_ms < COOP_OWNER_COOLDOWN_MS) || b->fight_until_ms > now)
        return b->better_since_ms = 0;
    int want = 0;
    if ((b->flags[o->self] & COOP_OBJ_TARGETING) && b->chase_since_ms && now - b->chase_since_ms >= COOP_OWNER_CHASE_MS) {
        want = 1;   /* its copy chases this game's Link: only this game's AI makes it go where it should */
    } else if (isfinite(mine_m) && isfinite(owner_m) && mine_m >= 0 && owner_m >= 0 && mine_m <= COOP_OWNER_NEAR_M &&
               mine_m + COOP_OWNER_MARGIN_M <= owner_m && (owner_m > COOP_OWNER_OWNER_FAR_M || mine_m <= COOP_OWNER_CHASE_NEAR_M)) {
        if (!b->better_since_ms) b->better_since_ms = now;
        want = now - b->better_since_ms >= COOP_OWNER_HOLD_MS;
    } else {
        b->better_since_ms = 0;
    }
    if (!want) return 0;
    b->ask_to = b->owner, b->ask_epoch = b->epoch, b->ask_ms = now, b->better_since_ms = 0;
    o->stats.asks++;
    CoopOwnerCtl c = {COOP_OWNER_ASK, b->area, b->id, b->epoch, 0};
    send_ctl(o, b->owner, &c);
    return 1;
}

int coop_owner_answer(CoopOwner *o, CoopObjectId id, int member, const void *state, size_t n, uint64_t now) {
    now = clock_of(o, now);
    Obj *b = find(o, self_area(o), id);
    if (!b || b->owner != o->self || !member || b->give_to != member || n > COOP_OWNER_STATE_MAX || (n && !state)) return 0;
    CoopOwnerState s;
    uint8_t buf[COOP_OWNER_STATE_HEAD + COOP_OWNER_STATE_MAX];
    memset(&s, 0, sizeof s);
    s.area = b->area, s.id = b->id, s.epoch = b->epoch, s.n = (uint8_t)n;
    if (n) memcpy(s.state, state, n);
    const size_t len = coop_owner_state_pack(buf, sizeof buf, &s);
    if (!len) return 0;
    b->give_ms = now;   /* the promise lasts until the asker's claim, ACK or COOP_OWNER_GIVE_MS */
    o->stats.answers++;
    send_raw(o, member, 1, buf, len);
    return 1;
}

int coop_owner_decline(CoopOwner *o, CoopObjectId id, int member, uint64_t now) {
    clock_of(o, now);
    Obj *b = find(o, self_area(o), id);
    if (!b || b->owner != o->self || !member || b->give_to != member) return 0;
    b->give_to = 0;
    o->stats.declines++;
    send_refusal(o, member, b, b->epoch);
    return 1;
}

/* ---- time */

static void send_present(CoopOwner *o, uint64_t now) {
    const Mem *s = &o->m[o->self];
    CoopOwnerPresent p;
    uint8_t buf[COOP_OWNER_PRESENT_HEAD + 17 * COOP_OWNER_PRESENT_MAX];
    memset(&p, 0, sizeof p);
    p.area = s->area, p.status = s->status;
    for (unsigned i = 0, parts = 0;; i++) {
        const int last = i >= COOP_OWNER_OBJECTS;
        if (!last) {
            const Obj *b = &o->o[i];
            if (b->used && b->area == s->area && listed(o, b, o->self, now)) p.e[p.n].id = b->id, p.e[p.n].flags = b->flags[o->self], p.n++;
        }
        if (p.n == COOP_OWNER_PRESENT_MAX || (last && (p.n || !parts))) {   /* (an empty list still says the area and status) */
            p.seq = ++o->seq;
            send_raw(o, 0, 0, buf, coop_owner_present_pack(buf, sizeof buf, &p));
            p.n = 0, parts++;
        }
        if (last) break;
    }
    o->present_ms = now, o->dirty = 0;
}

static void ask_timeout(CoopOwner *o, Obj *b, uint64_t now) {
    if (b->owner != b->ask_to || b->epoch != b->ask_epoch) {
        b->ask_to = 0;
        return;
    }
    if (now - b->ask_ms < COOP_OWNER_ASK_MS) return;
    b->ask_to = 0;
    o->stats.timeouts++;
    if (fit(o, b, o->self, now)) claim_self(o, b, now, COOP_CLAIM_ASK_TIMEOUT, NULL, 0);   /* from the last sample this game has */
}

void coop_owner_tick(CoopOwner *o, uint64_t now) {
    now = clock_of(o, now);
    const uint64_t area = self_area(o);
    if (!area) return;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) {
        Obj *b = &o->o[i];
        if (!b->used) continue;
        if (b->owner) {
            if (!fit(o, b, b->owner, now)) vacate(o, b, now, now, 0);
            else if (b->owner != o->self && now - b->heard_ms >= COOP_OWNER_SILENT_MS) vacate(o, b, now, b->heard_ms + COOP_OWNER_SILENT_MS, b->owner);
        }
        if (b->give_to && now - b->give_ms >= COOP_OWNER_GIVE_MS) b->give_to = 0;
        if (!listed(o, b, o->self, now)) b->chase_since_ms = 0, b->better_since_ms = 0;
        if (b->owner) {
            if (b->ask_to) ask_timeout(o, b, now);
            continue;
        }
        if (!any_fresh(o, b, now)) {   /* nobody has it loaded any more: forgotten */
            memset(b, 0, sizeof *b);
            continue;
        }
        const int rank = rank_of(o, b, o->self, now);
        if (rank < 0) continue;
        /* A first listing waits for the others' lists and the owners' answers; a vacancy that began earlier does not. */
        const uint64_t base = b->vacant_ms ? b->vacant_ms : b->first_ms + COOP_OWNER_SETTLE_MS;
        if (now >= base + (uint64_t)rank * COOP_OWNER_STAGGER_MS) claim_self(o, b, now, b->excluded ? COOP_CLAIM_SILENT : COOP_CLAIM_ELECTED, NULL, 0);
    }
    if (now - o->present_ms >= COOP_OWNER_PRESENT_MS || (o->dirty && now - o->present_ms >= COOP_OWNER_PRESENT_MIN_MS)) send_present(o, now);
}

/* ---- questions */

int coop_owner_owner(const CoopOwner *o, CoopObjectId id, uint32_t *epoch) {
    const uint64_t area = self_area(o);
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) {
        const Obj *b = &o->o[i];
        if (b->used && b->area == area && b->id.key == id.key && b->id.session == id.session) {
            if (epoch) *epoch = b->epoch;
            return b->owner;
        }
    }
    if (epoch) *epoch = 0;
    return 0;
}

unsigned coop_owner_owned(const CoopOwner *o, CoopObjectId *ids, uint32_t *epochs, unsigned cap) {
    unsigned n = 0;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS && n < cap; i++) {
        const Obj *b = &o->o[i];
        if (!b->used || b->owner != o->self || b->area != self_area(o)) continue;
        if (ids) ids[n] = b->id;
        if (epochs) epochs[n] = b->epoch;
        n++;
    }
    return n;
}

/* the fit members of a record, with or without the unready ones (this game's own clock: the last time any call gave the engine) */
static uint32_t listers_mask(const CoopOwner *o, CoopObjectId id, int with_unready) {
    const uint64_t area = self_area(o);
    uint32_t mask = 0;
    for (unsigned i = 0; area && i < COOP_OWNER_OBJECTS; i++) {
        const Obj *b = &o->o[i];
        if (!b->used || b->area != area || b->id.key != id.key || b->id.session != id.session) continue;
        for (int m = 1; m <= COOP_OWNER_MEMBERS; m++)
            if (fit(o, b, m, o->now) && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;
        break;
    }
    return mask;
}

uint32_t coop_owner_listers(const CoopOwner *o, CoopObjectId id) { return listers_mask(o, id, 1); }
uint32_t coop_owner_ready_listers(const CoopOwner *o, CoopObjectId id) { return listers_mask(o, id, 0); }

/* the members that COUNT for the object's fight: the fit ones, and a member that went silent (no list of any kind taken from it for COOP_OWNER_LIST_TTL_MS) keeps counting until
   `grace_ms` after its last listing of the object, if it is still accepted, in the area and with no status. A member whose lists go on without the object is not silent: its listing
   lapses with the TTL as it always did. The election does not use this: who may own is decided by the TTL alone. */
uint32_t coop_owner_counted(const CoopOwner *o, CoopObjectId id, uint64_t grace_ms) {
    const uint64_t area = self_area(o);
    uint32_t mask = listers_mask(o, id, 1);
    for (unsigned i = 0; area && i < COOP_OWNER_OBJECTS; i++) {
        const Obj *b = &o->o[i];
        if (!b->used || b->area != area || b->id.key != id.key || b->id.session != id.session) continue;
        for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
            const Mem *x = &o->m[m];
            const uint64_t at = b->listed_ms[m];
            if (m != o->self && accepted(o, m) && x->area == b->area && !x->status && at && o->now - x->seq_at >= COOP_OWNER_LIST_TTL_MS && o->now - at < grace_ms) mask |= 1u << m;
        }
        break;
    }
    return mask;
}

/* the members that list it READY and are downed: unfit while they bleed out (they own nothing) but not gone, a game that is got up lists it again; dead ones are not */
uint32_t coop_owner_downed_listers(const CoopOwner *o, CoopObjectId id) {
    const uint64_t area = self_area(o);
    uint32_t mask = 0;
    for (unsigned i = 0; area && i < COOP_OWNER_OBJECTS; i++) {
        const Obj *b = &o->o[i];
        if (!b->used || b->area != area || b->id.key != id.key || b->id.session != id.session) continue;
        for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
            const Mem *x = &o->m[m];
            if (x->area == b->area && (x->status & COOP_OWNER_ST_DOWNED) && !(x->status & COOP_OWNER_ST_DEAD) && listed(o, b, m, o->now) &&
                !(b->flags[m] & COOP_OBJ_UNREADY))
                mask |= 1u << m;
        }
        break;
    }
    return mask;
}

int coop_owner_area_lead(const CoopOwner *o, uint64_t area, int exclude) {
    int lead = 0;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
        if (m == exclude || !accepted(o, m) || o->m[m].area != area || o->m[m].status || !area) continue;
        if (!lead || before(o, m, lead)) lead = m;
    }
    return lead;
}

uint32_t coop_owner_area_members(const CoopOwner *o, uint64_t area) {
    uint32_t mask = 0;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++)
        if (m != o->self && o->m[m].accepted && area && o->m[m].area == area) mask |= 1u << m;
    return mask;
}
