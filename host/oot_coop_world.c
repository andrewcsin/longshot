/* (longshot) Co-op's shared world, the game side, for the supported build e0f3ccfa (host/coop_world.h is the layer, docs/coop.md "The shared world").

   What this file does today: a pot or a crate that one game breaks is broken in the other games of the same area too, also in a game that enters
   later. Nothing else of the world is shared yet (enemies, drops and bosses are later changes) and nothing changes with co-op off, the rule absent,
   this game opted out (coop_world_share=0 or HOS_COOP_WORLD_SHARE=0) or on a temporary copy: Link's update then reads one value and returns.

   Where it runs. Everything that reads or calls the game runs in Link's own update (host/hos_main.c hos_oot_lift_player), on the guest thread that
   updates him, once a frame at most and the walk at most every WALK_MS: never on the session's, the network's or the render thread. The session's
   thread only pushes what arrives into the layer's ring (under W.lock); the game's thread takes it from there.

   What it reads. The live actors, from the actor system's name-indexed tree (the same registry the game's own lookups walk), each pointer checked
   against the guest window, at most WALK_MAX entries. An actor counts when it is in the map (state 4), is a placed one (its instance record holds a
   placement hash, not all ones: the same in every game, unlike its number and address) and is a breakable: its actor file name starts with a family
   named below, it is not a respawning or a dream one, and it has a life component that points back to it and a death component.

   What it detects. A breakable has broken when its death component says a death was requested (bit 14 of the death flags: the game's own state for any
   break, a sword, a bomb, a throw that lands, which does not touch the pot's life) or its life reads 0 (the same moment for a sword or a bomb). One that
   leaves the registry within BREAK_NEAR_M of Link (8 m if it was moved) and stays away for BREAK_HOLD_MS has broken too; one that leaves from farther
   away was unloaded and is not a break. Each break is told to the layer once (coop_world_break), which sends it to the members in the area.

   What it does. A breakable the room has broken and this game has not (coop_world_room_broke) is broken the game's own way: its life value is written 0,
   which the game's own life step takes for a life that ran out (a death request, its drop, its effect, the game's own note that the placement is gone).
   Only when that is not seen to start a death within APPLY_DELETE_MS is the actor removed with the game's generic delete (no drop, no effect). Both go
   through the WORLD writer (durable capability: a normal save, the room accepted and backed up, never a temporary copy), so a revoked consent never
   reaches the game, and only for an actor this game itself lists, never one a packet names.

   The game's routines and structures (this build's addresses; the other players' adapter names the first two):
   - the actor system [0x84eb0d90]: its tree at +56 (a node's left at +0, right at +8), an entry is the node minus 8, the entry's actor at +40 and the
     next actor of the same key at +56. The system's lock (f_851047f0, unlock f_851048a0, a recursive mutex) is held around the walk.
   - an actor: its number +0x18, its state +0x2c (4: in the map), its file name's pointer +0x260, its components +0x270 (the death component at +0x1c0,
     the life component at +0x2b8), its instance record +0x3d8 (the placement hash at record +0x88, the record's flags at +0x14: bit 3 says the game keeps the
     placement's state by its hash, which is only logged here), its place +0x31c.
   - a life component: its vtable (0x84b6c460), its actor at +0x18, the pointer to its value cell at +0x1c10 (the value, quarter hearts, at cell +8).
   - a death component: its flags at +0x20: bit 13 armed, bit 14 a death was requested, bits 1 to 3 the stage of it.
   - the generic delete f_800c6490(actor, mode).
   Switches: HOS_COOP_WORLD_SHARE=0 or coop_world_share=0 in longshot_options.ini is the player's own opt-out (the environment wins). HOS_COOP_TRACE
   logs every listed, broken, applied and removed breakable. On another build of the game than e0f3ccfa, or when a routine is not in the image, the
   shared world is off and one line says so. */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hos.h"
#include "coop.h"
#include "coop_gameplay.h"
#include "coop_world.h"
#include "oot_coop.h"
#include "../gpu/vk/compat/longshot_env.h"

int hos_ini_option(const char *key, int otherwise);   /* (nn_applet.c: the options file) */
int hos_oot_current_map(char *out, size_t cap);        /* (hos_main.c) */

#define WORLD_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define ACTOR_SYS 0x84eb0d90ULL        /* [..]: the actor system */
#define SYS_LOCK_FN 0x851047f0ULL      /* (system): its mutex */
#define SYS_UNLOCK_FN 0x851048a0ULL
#define ACTOR_DELETE_FN 0x800c6490ULL  /* (actor, mode): the generic delete */
#define LIFE_VTABLE 0x84b6c460ULL

enum {
    A_ID = 0x18, A_STATE = 0x2c, A_FILE = 0x260, A_PARTS = 0x270, A_RECORD = 0x3d8, A_POS = 0x31c, A_SIZE = 0x400,
    PARTS_DEATH = 0x1c0, PARTS_LIFE = 0x2b8, LIFE_OWNER = 0x18, LIFE_CELL = 0x1c10, CELL_VALUE = 8,
    DEATH_FLAGS = 0x20, DEATH_ARMED = 0x2000, DEATH_REQUESTED = 0x4000, DEATH_STAGE = 0xe,
    RECORD_FLAGS = 0x14, RECORD_KEYED_BIT = 3,
    RECORD_HASH = 0x88,
    SYS_TREE = 56, ENTRY_ACTOR = 40, ENTRY_NEXT = 56,
    WALK_MAX = 4096,       /* entries of one walk */
    ITEMS = 192,           /* breakables this game keeps track of */
    NAME_MAX_LEN = 63,
    APPLY_PER_WALK = 8     /* the room's breaks carried out in one walk: the guest thread is not flooded */
};
enum { WALK_MS = 100, BREAK_HOLD_MS = 700, APPLY_DELETE_MS = 1500, FORGET_MS = 5000, REFRESH_MS = 100 };
#define BREAK_NEAR_M 3.0f
#define BREAK_NEAR_MOVED_M 8.0f
#define MOVED_M 0.5f
static const uint64_t game_fns[] = {ACTOR_DELETE_FN};

/* The breakable families, by the prefix of the actor file's name (the game's own naming: a pot, a crate). A respawning or a dream one is left out: the
   game puts it back, and the room's set would take it away again at every respawn. */
static const char *const families[] = {"Obj_Pot_", "Obj_BrokenBox_"};

typedef struct {
    uint64_t actor, hash;
    uint32_t number;
    float first[3], pos[3];
    int32_t life;
    uint64_t seen_ms, gone_ms, tried_ms, applied_ms;
    uint8_t used, listed, reported, applied, removed, dying, refused, death_said, left_said;
} Item;

/* What one walk saw: the actors a family's name picked out (in the map), and how many of them were listed and why each of the others was not. */
typedef struct { unsigned named, listed, no_placement, no_life, no_death; } Census;

typedef struct { uint64_t actor, hash; uint32_t number; int mode; } WorldWrite;
enum { WRITE_LIFE, WRITE_DELETE };

static struct {
    int on;                      /* registered with the session: Link's update runs (atomic) */
    int trace, share, known, locks;
    SRWLOCK lock;                /* around the layer (the session's thread pushes, the game's thread does the rest) */
    SRWLOCK game_lock;           /* Link's update: one guest worker at a time */
    CoopWorld world;
    uint64_t refresh_ms, walk_ms, said_ms, area_token;
    char area[COOP_POS_TEXT + 1];
    Item item[ITEMS];
    unsigned full;               /* breakables not tracked for want of room */
    struct { unsigned listed, breaks, vanished, applied, deleted, refused, walks; } n, said;
    Census census;               /* the last walk's: what a first run in the real game reads when nothing is listed */
    CoopGameplayTicket ticket;
    int ticketed;
} W = {.lock = SRWLOCK_INIT, .game_lock = SRWLOCK_INIT};

/* ---- reading the game (a pointer the game holds is followed only inside the guest window, above its first MB) */

static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }
static uint64_t rd64(Ctx *c, uint64_t a) { return rd_ok(a, 8) ? recomp_load64(c, a) : 0; }
static uint32_t rd32(Ctx *c, uint64_t a) { return rd_ok(a, 4) ? (uint32_t)recomp_load32(c, a) : 0; }
static float rdf(Ctx *c, uint64_t a) { const uint32_t u = rd32(c, a); float f; memcpy(&f, &u, 4); return f; }

/* The text at a guest address, only when it is printable and ends within cap bytes. */
static const char *text_at(Ctx *c, uint64_t a, char *out, size_t cap) {
    size_t i = 0;
    out[0] = 0;
    for (; i + 1 < cap && rd_ok(a + i, 1); i++) {
        const unsigned ch = (unsigned)recomp_load8(c, a + i);
        if (!ch) break;
        if (ch < 32 || ch > 126) { i = 0; break; }
        out[i] = (char)ch;
    }
    out[i] = 0;
    return out;
}

typedef struct { uint64_t x[8]; } Call;
static uint64_t game_call(Ctx *c, uint64_t fn, const Call *k) {
    A64Fn f = a64_lookup(fn);
    if (!f) return 0;
    const Ctx saved = *c;
    const uint64_t sp = (c->x[31] - 0x100) & ~0xfULL;   /* below what the hook's function holds under its stack pointer */
    for (int i = 0; i < 8; i++) c->x[i] = k->x[i];
    c->x[31] = sp, c->x[30] = 0;
    f(c);
    const uint64_t r = c->x[0];
    *c = saved;
    return r;
}

/* A family of this build's breakables, by name; a respawning or a dream one (the game puts it back by itself: it keeps no state by its placement) is not. */
static int is_breakable_name(const char *name) {
    for (size_t i = 0; i < sizeof families / sizeof *families; i++)
        if (!strncmp(name, families[i], strlen(families[i]))) return strstr(name, "Respawn") == NULL && strstr(name, "Dream") == NULL;
    return 0;
}

/* One actor of the registry: 1 when it is a placed breakable in the map; its facts in out. dying: its death component says a death was requested.
   armed: the death component is idle and armed, so a life that runs out starts a death. keyed: the record says the game keeps this placement's state by
   its hash (only logged: a wrong guess at that bit must not take a pot out of the world). flags: the death component's word as it is (logged).
   census (may be NULL): counts the actors a family's name picked out and why each was or was not listed. */
typedef struct { uint64_t actor, hash; uint32_t number, flags; int32_t life; float pos[3]; uint8_t dying, armed, keyed; } Seen;
static int seen_of(Ctx *c, uint64_t actor, Seen *out, Census *census) {
    if (!rd_ok(actor, A_SIZE) || rd32(c, actor + A_STATE) != 4) return 0;
    char name[NAME_MAX_LEN + 1];
    text_at(c, rd64(c, actor + A_FILE), name, sizeof name);
    if (!is_breakable_name(name)) return 0;
    if (census) census->named++;
    const uint64_t record = rd64(c, actor + A_RECORD);
    const uint64_t hash = rd_ok(record + RECORD_HASH, 8) ? rd64(c, record + RECORD_HASH) : ~0ULL;
    if (hash == ~0ULL || !hash) { if (census) census->no_placement++; return 0; }   /* an actor the game made (a thrown or a dropped one) has no placement */
    const uint64_t parts = rd64(c, actor + A_PARTS);
    const uint64_t life = rd64(c, parts + PARTS_LIFE), death = rd64(c, parts + PARTS_DEATH);
    if (!rd_ok(life, LIFE_CELL + 8) || rd64(c, life) != LIFE_VTABLE || rd64(c, life + LIFE_OWNER) != actor) { if (census) census->no_life++; return 0; }
    if (!rd_ok(death, DEATH_FLAGS + 4)) { if (census) census->no_death++; return 0; }
    const uint64_t cell = rd64(c, life + LIFE_CELL);
    if (!rd_ok(cell, CELL_VALUE + 4)) { if (census) census->no_life++; return 0; }
    const uint32_t flags = rd32(c, death + DEATH_FLAGS);
    if (census) census->listed++;
    out->actor = actor, out->hash = hash, out->number = rd32(c, actor + A_ID), out->life = (int32_t)rd32(c, cell + CELL_VALUE), out->flags = flags;
    out->dying = (flags & DEATH_REQUESTED) != 0;
    out->armed = (flags & (DEATH_ARMED | DEATH_REQUESTED)) == DEATH_ARMED && (flags & DEATH_STAGE) == 0;
    out->keyed = (uint8_t)(rd_ok(record + RECORD_FLAGS, 4) && (rd32(c, record + RECORD_FLAGS) >> RECORD_KEYED_BIT & 1));
    for (int i = 0; i < 3; i++) out->pos[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
    return 1;
}

/* The registry walk: every placed breakable in the map into out (up to cap). */
static unsigned walk(Ctx *c, Seen *out, unsigned cap, Census *census) {
    const uint64_t system = rd64(c, ACTOR_SYS);
    if (!rd_ok(system, SYS_TREE + 8)) return 0;
    const int locked = a64_lookup(SYS_LOCK_FN) && a64_lookup(SYS_UNLOCK_FN);
    uint64_t pending[64];
    unsigned depth = 0, visited = 0, n = 0;
    if (locked) { const Call k = {.x = {system}}; game_call(c, SYS_LOCK_FN, &k); }
    uint64_t node = rd64(c, system + SYS_TREE);
    while ((node || depth) && visited < WALK_MAX && n < cap) {
        if (!node) { node = pending[--depth]; continue; }
        if (!rd_ok(node, 16) || depth >= 64) break;
        const uint64_t left = rd64(c, node), right = rd64(c, node + 8);
        if (right) pending[depth++] = right;
        uint64_t entry = node - 8;
        for (; entry && visited < WALK_MAX && n < cap; visited++) {
            if (!rd_ok(entry, ENTRY_NEXT + 8)) { visited = WALK_MAX; break; }
            if (seen_of(c, rd64(c, entry + ENTRY_ACTOR), &out[n], census)) n++;
            entry = rd64(c, entry + ENTRY_NEXT);
        }
        node = left;
    }
    if (locked) { const Call k = {.x = {system}}; game_call(c, SYS_UNLOCK_FN, &k); }
    return n;
}

/* ---- the writer: the game thread's only way of changing the game, behind the durable capability */

static int world_write(void *game, const void *payload) {
    Ctx *c = game;
    const WorldWrite *w = payload;
    if (!w->actor || !w->hash || (w->mode != WRITE_LIFE && w->mode != WRITE_DELETE)) return 0;
    Seen s;
    if (!seen_of(c, w->actor, &s, NULL) || s.hash != w->hash || s.number != w->number) return 0;   /* the actor this game listed, still that one */
    if (w->mode == WRITE_LIFE) {
        if (s.life <= 0 || s.dying || !s.armed) return 0;           /* already breaking, or not in a state a life that runs out starts a death in */
        const uint64_t cell = rd64(c, rd64(c, rd64(c, w->actor + A_PARTS) + PARTS_LIFE) + LIFE_CELL);
        recomp_store32(c, cell + CELL_VALUE, 0);
        return 1;
    }
    const Call k = {.x = {w->actor, 0}};
    game_call(c, ACTOR_DELETE_FN, &k);
    return 1;
}

/* ---- the session's side (the session's thread): what arrives is pushed, never acted on */

static void on_message(int from, const uint8_t *bytes, size_t n, void *user) {
    (void)user;
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !coop_member_accepted(from)) return;
    CoopView v;
    coop_view_get(&v);
    uint64_t session = 0;
    for (int i = 0; i < v.n && i < COOP_MAX_MEMBERS; i++) if (v.member[i].id == from) session = v.member[i].session;
    AcquireSRWLockExclusive(&W.lock);
    coop_world_push(&W.world, 0, from, session, bytes, n, coop_now_ms());
    ReleaseSRWLockExclusive(&W.lock);
}

static void on_event(int from, uint64_t session, uint64_t id, const uint8_t *bytes, size_t n, void *user) {
    (void)user, (void)id;
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE)) return;
    AcquireSRWLockExclusive(&W.lock);
    coop_world_push(&W.world, 1, from, session, bytes, n, coop_now_ms());
    ReleaseSRWLockExclusive(&W.lock);
}

static int sink_datagram(void *user, int member, const uint8_t *bytes, size_t n) {
    (void)user;
    return coop_send_to(member, COOP_K_WORLD, bytes, n);
}
static int sink_event(void *user, int member, const uint8_t *bytes, size_t n) {
    (void)user;
    return coop_send_event(member, COOP_K_WORLD_EVENT, bytes, n) == COOP_EVENT_QUEUED;
}

/* ---- Link's update */

/* What the room and the game say now, for the layer: the rule's bits (0 unless every consent is there), the roster's sessions, the accepted
   members, this game's area. Called from Link's update; the session's own locks are only tried, so a busy thread means the last answer stands.
   When everything but the room's acceptance is there (the rule is on, nothing opted out, a normal save, in the room) the room says holding: a member
   arrived or left, so every game must accept the room again (or the relay went silent and this member joins it again), and the layer keeps what it
   knew until then, so the member that arrives is given the breaks. Any other missing consent says nothing at all, and the layer forgets. */
static void refresh(uint64_t now, int playing, CoopWorldRoom *room) {
    memset(room, 0, sizeof *room);
    W.ticketed = 0;
    CoopOffer offer;
    CoopGameplayTicket ticket;
    if (!playing || !W.share || coop_profile_active() || !hos_oot_coop_offer(&offer)) return;
    const unsigned bits = coop_world_rule_bits(&offer.rules);
    if (!bits) return;
    CoopView v;
    coop_view_get(&v);
    if ((v.state != COOP_JOINED && v.state != COOP_RECONNECTING) || v.self < 1 || v.self > COOP_OWNER_MEMBERS) return;
    if (v.state == COOP_RECONNECTING || !offer.accepted || !hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, 0, &ticket)) {
        room->self = v.self, room->session[v.self] = v.session, room->holding = 1;
        return;
    }
    room->bits = bits, room->self = v.self;
    room->session[v.self] = v.session;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
        CoopGameplayTicket t;
        if (m != v.self && hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, (unsigned)m, &t)) {
            room->accepted |= 1u << m, room->session[m] = t.session;
        }
    }
    char area[COOP_POS_TEXT + 1] = {0};
    if (hos_oot_current_map(area, sizeof area) > 0 && area[0]) room->area = coop_owner_area_token(area);
    if (strcmp(area, W.area)) {
        snprintf(W.area, sizeof W.area, "%s", area);
        if (W.trace) hos_log("coop: world: this game is in %s", area[0] ? area : "no map");
    }
    W.ticket = ticket, W.ticketed = 1;
    (void)now;
}

static Item *item_of(uint64_t hash) {
    for (unsigned i = 0; i < ITEMS; i++) if (W.item[i].used && W.item[i].hash == hash) return &W.item[i];
    return NULL;
}
static Item *item_new(uint64_t hash) {
    for (unsigned i = 0; i < ITEMS; i++)
        if (!W.item[i].used) { memset(&W.item[i], 0, sizeof W.item[i]); W.item[i].used = 1, W.item[i].hash = hash; return &W.item[i]; }
    W.full++;
    return NULL;
}

static float dist(const float *a, const float *b) { return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); }

static int told_break(Item *it, const char *why, uint64_t now) {
    it->reported = 1;
    AcquireSRWLockExclusive(&W.lock);
    const int fresh = coop_world_break(&W.world, (CoopObjectId){0, it->hash}, now);
    ReleaseSRWLockExclusive(&W.lock);
    W.n.breaks += fresh != 0;
    if (W.trace)
        hos_log("coop: world: a breakable (placement %016llx) broke here (%s): %s", (unsigned long long)it->hash, why,
                fresh ? "told to the room" : "the room already had it");
    return fresh;
}

/* One walk's facts against what was listed before: new ones, ones that broke, ones that left. link: Link's place. */
static void note(const Seen *seen, unsigned n, const float link[3], uint64_t now) {
    for (unsigned i = 0; i < ITEMS; i++) W.item[i].listed = 0;
    for (unsigned k = 0; k < n; k++) {
        const Seen *s = &seen[k];
        Item *it = item_of(s->hash);
        if (it && it->number != s->number) {   /* another actor with the same placement: a new one (the game put it back) */
            memset(it, 0, sizeof *it);
            it->used = 1, it->hash = s->hash;
        }
        if (!it && !(it = item_new(s->hash))) continue;
        if (!it->number) {
            it->number = s->number;
            memcpy(it->first, s->pos, sizeof it->first);
            W.n.listed++;
            if (W.trace) hos_log("coop: world: lists a breakable at %.2f %.2f %.2f (placement %016llx, life %d, %s, %s, death flags 0x%x)", s->pos[0], s->pos[1], s->pos[2],
                                 (unsigned long long)s->hash, (int)s->life, s->keyed ? "kept by its placement" : "not kept by its placement",
                                 s->armed ? "death armed" : "death not armed", (unsigned)s->flags);
        }
        it->actor = s->actor, it->life = s->life, it->dying = s->dying, it->listed = 1, it->seen_ms = now, it->gone_ms = 0;
        memcpy(it->pos, s->pos, sizeof it->pos);
        if (W.trace && it->applied && s->dying && !it->death_said) {
            it->death_said = 1;
            hos_log("coop: world: placement %016llx: the room's break started its death %llu ms after the write", (unsigned long long)it->hash,
                    (unsigned long long)(now - it->applied_ms));
        }
        if (!it->reported && s->dying) told_break(it, "its death was requested", now);
        else if (!it->reported && !it->applied && s->life <= 0) told_break(it, "its life reads 0", now);   /* (not the life this game wrote itself) */
    }
    for (unsigned i = 0; i < ITEMS; i++) {
        Item *it = &W.item[i];
        if (!it->used || it->listed) continue;
        if (!it->gone_ms) it->gone_ms = now;
        if (W.trace && it->applied && !it->left_said) {
            it->left_said = 1;
            hos_log("coop: world: placement %016llx: left the map %llu ms after the write", (unsigned long long)it->hash, (unsigned long long)(now - it->applied_ms));
        }
        if (!it->reported && !it->removed && it->life > 0 && now - it->gone_ms >= BREAK_HOLD_MS) {
            const float near = dist(it->first, it->pos) > MOVED_M ? BREAK_NEAR_MOVED_M : BREAK_NEAR_M;
            if (dist(it->pos, link) <= near && W.area[0]) {
                W.n.vanished++;
                told_break(it, "it left the map beside Link", now);
            } else
                it->removed = 1;   /* gone from far away: the area unloaded it, no break */
        }
        if (now - it->gone_ms >= FORGET_MS) memset(it, 0, sizeof *it);
    }
}

/* The room's breaks, carried out on this game's own copies: the life written 0 (the game's own break); if no death has started APPLY_DELETE_MS after the
   first try, the actor is removed. One that is already breaking by itself was reported by the walk and is left alone. */
static void carry_out(Ctx *c, uint64_t now) {
    unsigned done = 0;
    for (unsigned i = 0; i < ITEMS && done < APPLY_PER_WALK; i++) {
        Item *it = &W.item[i];
        if (!it->used || !it->listed || it->reported || it->removed) continue;
        AcquireSRWLockExclusive(&W.lock);
        const int room = coop_world_room_broke(&W.world, (CoopObjectId){0, it->hash});
        ReleaseSRWLockExclusive(&W.lock);
        if (!room) continue;
        WorldWrite w = {it->actor, it->hash, it->number, WRITE_LIFE};
        if (!it->tried_ms) it->tried_ms = now;
        if (!it->applied) {
            const int r = hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c);
            if (r > 0) {
                it->applied = 1, it->applied_ms = now, done++, W.n.applied++;
                AcquireSRWLockExclusive(&W.lock);
                coop_world_applied(&W.world);
                ReleaseSRWLockExclusive(&W.lock);
                if (W.trace) hos_log("coop: world: the room broke placement %016llx: its life is written 0", (unsigned long long)it->hash);
            } else if (r == 0 && !it->refused) {
                it->refused = 1, W.n.refused++;   /* (not armed yet, or the ticket just ended: tried again next walk; counted once) */
            }
        }
        if (now - it->tried_ms >= APPLY_DELETE_MS) {   /* no death started: it does not break by itself */
            w.mode = WRITE_DELETE;
            if (hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c) > 0) {
                it->removed = 1, done++, W.n.deleted++;
                if (W.trace) hos_log("coop: world: placement %016llx did not start to break: removed", (unsigned long long)it->hash);
            }
        }
    }
}

static void say(uint64_t now) {
    if (now - W.said_ms < 10000) return;
    W.said_ms = now;
    if (!memcmp(&W.n, &W.said, sizeof W.n)) return;
    W.said = W.n;
    hos_log("coop: world: breakables listed %u, broken here %u (%u left the map beside Link), the room's applied %u and removed %u, refused %u, "
            "%u walks, %u untracked for want of room; the layer pushed %u, took %u, refused %u, kept %u of the room's; "
            "the last walk saw %u named for a family (%u listed, %u with no placement, %u with no life component, %u with no death component)",
            W.n.listed, W.n.breaks, W.n.vanished, W.n.applied, W.n.deleted, W.n.refused, W.n.walks, W.full, W.world.stats.pushed, W.world.stats.taken,
            W.world.stats.refused, W.world.stats.breaks_known, W.census.named, W.census.listed, W.census.no_placement, W.census.no_life, W.census.no_death);
}

void hos_oot_coop_world_update(Ctx *c, uint64_t actor) {
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !hos_oot_coop_playing()) return;
    if (!TryAcquireSRWLockExclusive(&W.game_lock)) return;
    const uint64_t now = coop_now_ms();
    CoopWorldRoom room;
    if (!W.refresh_ms || now - W.refresh_ms >= REFRESH_MS) {
        W.refresh_ms = now;
        refresh(now, 1, &room);
        AcquireSRWLockExclusive(&W.lock);
        coop_world_room(&W.world, &room, now);
        ReleaseSRWLockExclusive(&W.lock);
    }
    AcquireSRWLockExclusive(&W.lock);
    coop_world_frame(&W.world, now);
    const int shared = coop_world_on(&W.world, COOP_WORLD_BREAKABLES);
    ReleaseSRWLockExclusive(&W.lock);
    if (shared && W.ticketed && now - W.walk_ms >= WALK_MS) {
        W.walk_ms = now;
        W.n.walks++;
        Seen seen[ITEMS];
        Census census = {0};
        const unsigned n = walk(c, seen, ITEMS, &census);
        W.census = census;
        float link[3];
        for (int i = 0; i < 3; i++) link[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
        note(seen, n, link, now);
        carry_out(c, now);
        say(now);
    } else if (!shared) {
        memset(W.item, 0, sizeof W.item);   /* nothing is shared (any more): nothing is remembered */
    }
    ReleaseSRWLockExclusive(&W.game_lock);
}

void hos_oot_coop_world_start(void) {
    if (__atomic_load_n(&W.on, __ATOMIC_ACQUIRE)) return;
    const char *e = getenv("HOS_COOP_WORLD_SHARE");
    W.share = e ? !env_value_off(e) : hos_ini_option("coop_world_share", 1) != 0;   /* (on unless one says no, as the other players are shown) */
    W.trace = env_on("HOS_COOP_TRACE");
    W.known = !strcmp(hos_main_build_id, WORLD_BUILD);
    for (size_t i = 0; W.known && i < sizeof game_fns / sizeof game_fns[0]; i++) W.known = a64_lookup(game_fns[i]) != NULL;
    if (!W.known) {
        if (W.share) hos_log("coop: world: the shared world is off: this is not the build of the game (%.8s) its actors are known for", WORLD_BUILD);
        return;
    }
    const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_WORLD, COOP_GAMEPLAY_DURABLE, sizeof(WorldWrite), world_write};
    if (!hos_oot_coop_gameplay_register(&writer)) {
        hos_log("coop: world: another world writer already owns the durable slot; the shared world stays off");
        return;
    }
    const CoopWorldSink sink = {sink_datagram, sink_event, NULL, NULL};
    coop_world_init(&W.world, &sink);
    if (!coop_on_message(COOP_K_WORLD, on_message, NULL) || !coop_on_event(COOP_K_WORLD_EVENT, on_event, NULL)) {
        hos_log("coop: world: cannot register the world's message kinds; the shared world stays off");
        return;
    }
    __atomic_store_n(&W.on, 1, __ATOMIC_RELEASE);
    hos_log("coop: world: breakables can be shared (the room's coop_world rule decides; %s)", W.share ? "this game takes part" : "this game has opted out");
}

/* The present's tick: the game is not being played (the title screen, a load, no save, a temporary copy): the layer stops and forgets what it kept, so
   a room that is joined again or a save that is loaded again starts as a newcomer does. Never waits for Link's update. */
void hos_oot_coop_world_tick(int open) {
    if (open || !__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !TryAcquireSRWLockExclusive(&W.game_lock)) return;
    AcquireSRWLockExclusive(&W.lock);
    const int was = W.world.running;
    coop_world_room(&W.world, NULL, coop_now_ms());
    ReleaseSRWLockExclusive(&W.lock);
    memset(W.item, 0, sizeof W.item);
    W.ticketed = 0, W.refresh_ms = W.walk_ms = 0, W.area[0] = 0;
    ReleaseSRWLockExclusive(&W.game_lock);
    if (was && W.trace) hos_log("coop: world: the game is not being played: the shared world stops");
}
