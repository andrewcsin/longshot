/* The mods' damage rules on the game's side (rules.h): the table the site rules.lifeHit reads, and the
   C they call while one is published (hos_rules_life). How the damage path was found: docs/dev/reference/actors.md. */
#include "../hos.h"
#include "flags.h"
#include "game.h"
#include "rules.h"
#include "sites.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* the tables the sites read (host/game/sites.def's HOS_TABLE lines): NULL while no mod has a rule of theirs */
const void *volatile hos_rules_life_table;
const void *volatile hos_rules_spawn_table;

typedef struct {
    uint32_t n, taken, dealt;   /* (taken, dealt: how many rules of each side, so a hit of the other side looks no further) */
    uint32_t record;            /* actors.damaged is watched: every lowering write it reaches is noted (note_damage) */
    GameLifeRule rules[];
} LifeTable;

/* the rules last set, kept so that the damage watch can publish them again with its flag; and the flag */
static GameLifeRule *kept;
static int nkept, recording;

unsigned game_rules_features(void) {
    if (hos_game_is_mkw()) return 0;
    return (game_has(GAME_RULES_LIFE_APPLY) ? GAME_RULES_DAMAGE : 0u) | (game_has(GAME_RULES_LIFE_INIT) ? GAME_RULES_SPAWN : 0u);
}

/* the spawn rules' table, published apart ("rules.spawn"): n 0, none */
typedef struct {
    uint32_t n, pad;
    GameLifeRule rules[];
} SpawnTable;
static int spawn_published;

static int publish_spawn(const GameLifeRule *rules, int n) {
    int k = 0;
    for (int i = 0; i < n; i++) k += rules[i].side == GAME_RULE_SPAWN;
    if (!k) {
        if (!spawn_published) return 1;
        if (!hos_table_publish("rules.spawn", NULL)) return 0;
        spawn_published = 0;
        return 1;
    }
    SpawnTable *t = (SpawnTable *)malloc(sizeof *t + sizeof *rules * (size_t)k);
    if (!t) return 0;
    t->n = 0, t->pad = 0;
    for (int i = 0; i < n; i++)
        if (rules[i].side == GAME_RULE_SPAWN) t->rules[t->n++] = rules[i];
    if (!hos_table_publish("rules.spawn", t)) {
        free(t);
        return 0;
    }
    spawn_published = 1;
    return 1;
}

/* the table of these rules and the damage watch's flag, published; no rule and no watch: none (NULL) */
static int publish(const GameLifeRule *rules, int n, int record) {
    if (n < 0 || !rules) n = 0;
    int hits = 0;   /* (the damage rules: the spawn rules are the other table's) */
    for (int i = 0; i < n; i++) hits += rules[i].side != GAME_RULE_SPAWN;
    if (!hits && !record) return hos_table_publish("rules.life", NULL);
    LifeTable *t = (LifeTable *)malloc(sizeof *t + sizeof *rules * (size_t)(hits ? hits : 1));
    if (!t) return 0;
    t->n = 0, t->taken = t->dealt = 0, t->record = record ? 1u : 0u;
    for (int i = 0; i < n; i++) {
        if (rules[i].side == GAME_RULE_SPAWN) continue;
        t->rules[t->n++] = rules[i];
        if (rules[i].side == GAME_RULE_TAKEN) t->taken++;
        else t->dealt++;
    }
    if (hos_table_publish("rules.life", t)) return 1;
    free(t);   /* (never published: no reader can hold it) */
    return 0;
}

int game_rules_life_set(const GameLifeRule *rules, int n) {
    if (n < 0 || !rules) n = 0;
    GameLifeRule *copy = n ? (GameLifeRule *)malloc(sizeof *rules * (size_t)n) : NULL;
    if (n && !copy) return 0;
    if (n) memcpy(copy, rules, sizeof *rules * (size_t)n);
    if (!publish(copy, n, recording) || !publish_spawn(copy, n)) {
        free(copy);   /* (the damage table may be the new one: the next call, with the same rules, makes both again) */
        return 0;
    }
    free(kept);
    kept = copy, nkept = n;
    return 1;
}

/* ---- actors.damaged: the hits the site saw, noted on the game's threads, taken at the acquire phase ----

   A ring of DAMAGE_RING notes, each written by the thread that reached the write as a sequence lock: its sequence odd
   while it is written, 2 * (its ticket + 1) once whole. The taker reads a note's sequence, its fields, its sequence again:
   the same and the ticket's, it is whole; older, not written yet (read at the next take); newer, written over by a note
   DAMAGE_RING later (lost, counted). No lock and no wait on either side. */
#define DAMAGE_RING 256u
typedef struct {
    uint64_t seq, target;
    uint32_t old, life, hit;
    int32_t from;
} DamageNote;
static DamageNote ring[DAMAGE_RING];
static uint64_t ring_head;   /* (the next ticket: any thread) */
static uint64_t ring_tail;   /* (the next to take: the taker's) */
static uint64_t damage_epoch;   /* (one more each take: a failed swap's second pass of one hit is noted once) */
static unsigned damage_lost;

static void note_damage(uint64_t target, uint32_t old, uint32_t life, uint32_t hit, int from) {
    /* (a failed compare-and-swap goes through the site again with the same hit: noted once a take, per thread) */
    static _Thread_local struct { uint64_t target, epoch; uint32_t hit; int set; } was;
    const uint64_t epoch = __atomic_load_n(&damage_epoch, __ATOMIC_RELAXED);
    if (was.set && was.target == target && was.hit == hit && was.epoch == epoch) return;
    was.target = target, was.hit = hit, was.epoch = epoch, was.set = 1;
    const uint64_t t = __atomic_fetch_add(&ring_head, 1, __ATOMIC_RELAXED);
    DamageNote *n = &ring[t % DAMAGE_RING];
    __atomic_store_n(&n->seq, 2 * t + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&n->target, target, __ATOMIC_RELAXED);
    __atomic_store_n(&n->old, old, __ATOMIC_RELAXED);
    __atomic_store_n(&n->life, life, __ATOMIC_RELAXED);
    __atomic_store_n(&n->hit, hit, __ATOMIC_RELAXED);
    __atomic_store_n(&n->from, (int32_t)from, __ATOMIC_RELAXED);
    __atomic_store_n(&n->seq, 2 * t + 2, __ATOMIC_RELEASE);
}

int game_rules_damage_watch(int on) {
    on = on ? 1 : 0;
    if (on == recording) return 1;
    if (on) ring_tail = __atomic_load_n(&ring_head, __ATOMIC_ACQUIRE);   /* (nothing from before the watch) */
    if (!publish(kept, nkept, on)) return 0;
    recording = on;
    return 1;
}

int game_rules_damage_watching(void) { return recording; }

int game_rules_damage_take(GameDamage *out, int cap) {
    int k = 0;
    const uint64_t head = __atomic_load_n(&ring_head, __ATOMIC_ACQUIRE);
    if (head - ring_tail > DAMAGE_RING) {   /* (more than the ring holds since the last take: the oldest are gone) */
        damage_lost += (unsigned)(head - ring_tail - DAMAGE_RING);
        ring_tail = head - DAMAGE_RING;
    }
    while (ring_tail < head && k < cap) {
        const uint64_t t = ring_tail;
        const DamageNote *n = &ring[t % DAMAGE_RING];
        const uint64_t s1 = __atomic_load_n(&n->seq, __ATOMIC_ACQUIRE);
        if (s1 < 2 * t + 2) break;   /* (being written, or not yet: the next take reads it) */
        GameDamage d;
        d.target = __atomic_load_n(&n->target, __ATOMIC_RELAXED);
        d.old = __atomic_load_n(&n->old, __ATOMIC_RELAXED);
        d.life = __atomic_load_n(&n->life, __ATOMIC_RELAXED);
        d.hit = __atomic_load_n(&n->hit, __ATOMIC_RELAXED);
        d.from = __atomic_load_n(&n->from, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        const uint64_t s2 = __atomic_load_n(&n->seq, __ATOMIC_RELAXED);
        ring_tail++;
        if (s1 != 2 * t + 2 || s2 != s1) {   /* (written over by a later note) */
            damage_lost++;
            continue;
        }
        out[k++] = d;
    }
    __atomic_add_fetch(&damage_epoch, 1, __ATOMIC_RELAXED);
    return k;
}

unsigned game_rules_damage_lost(void) { return damage_lost; }

int64_t game_rules_hit(const GameLifeRule *rules, int n, int player, uint32_t type, int from, uint32_t hit) {
    if (!hit || !rules || n <= 0) return -1;
    const int side = player ? GAME_RULE_TAKEN : GAME_RULE_DEALT;
    int any = 0, has_lo = 0, has_hi = 0;
    double h = (double)hit;
    int64_t add = 0, lo = 0, hi = 0;
    for (int i = 0; i < n; i++) {
        const GameLifeRule *r = &rules[i];
        if (r->side != side) continue;
        if (r->has_target && (!type || r->target_hash != type)) continue;
        if (r->has_source_kind && (from < 0 || from != r->source_kind)) continue;
        if (r->has_damage_min && (int64_t)hit < r->damage_min) continue;
        if (r->has_damage_max && (int64_t)hit > r->damage_max) continue;
        any = 1;
        if (r->has_scale) h *= r->scale;
        if (r->has_add) add += r->add;
        if (r->has_min && (!has_lo || r->min > lo)) lo = r->min, has_lo = 1;
        if (r->has_max && (!has_hi || r->max < hi)) hi = r->max, has_hi = 1;
    }
    if (!any) return -1;
    /* (scales are finite and 0 or more, so h is too; held to 2^40 before it is a whole number: far past any life) */
    if (!(h >= 0)) h = 0;
    if (h > 1099511627776.0) h = 1099511627776.0;
    int64_t q = (int64_t)floor(h + 0.5);   /* (the nearest quarter heart, halves up: h is never negative) */
    q += add;
    if (has_lo && q < lo) q = lo;
    if (has_hi && q > hi) q = hi;   /* (after the min: the smallest max wins when the two cross) */
    if (q < 0) q = 0;               /* (a rule never heals) */
    return q;
}

uint32_t game_rules_life_apply(const GameLifeRule *rules, int n, int player, uint32_t type, int from, uint32_t old,
                               uint32_t next, uint32_t hit, int64_t cap) {
    /* (not a lowering: a heal, or the same life; or a hit of 0: the game lowering a life above its maximum) */
    if (next >= old || !hit) return next;
    const int64_t q = game_rules_hit(rules, n, player, type, from, hit);
    if (q < 0) return next;
    int64_t life = (int64_t)old - q;
    if (life < 0) life = 0;
    if (cap >= 0 && life > cap) life = cap;
    return (uint32_t)life;
}

uint32_t game_life_type(uint64_t component, char *name, int cap) {
    uint64_t resource = 0;
    char buf[64];
    if (name && cap > 0) name[0] = 0;
    if (!component || !game_peek_at(component, GAME_LIFE_RESOURCE_AT, &resource, 8) || !resource ||
        !game_peek_at(resource, GAME_RESOURCE_NAME_AT, buf, sizeof buf))
        return 0;
    /* (an actor's type name: a word of letters, digits and _ the game names actors with; anything else is not a name,
       as a freed or torn record's bytes would be) */
    size_t len = 0;
    while (len < sizeof buf && buf[len]) {
        const char ch = buf[len];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_')) return 0;
        len++;
    }
    if (!len || len == sizeof buf) return 0;
    if (name && cap > 0) {
        const size_t k = len < (size_t)cap - 1 ? len : (size_t)cap - 1;
        memcpy(name, buf, k);
        name[k] = 0;
    }
    return game_flag_hash(buf, len);
}

/* The last hit the rules made on this thread (the write's component, its life and the game's hit, and the ruled hit), for
   the Debug tab's guard that follows at the same write (hos_rules_hit). One a thread: a hook and its guard run on the
   thread that runs the write */
static _Thread_local struct { uint64_t target; uint32_t old, raw, ruled; int set; } last;

uint32_t hos_rules_hit(uint64_t target, uint32_t old, uint32_t hit) {
    const int mine = last.set && last.target == target && last.old == old && last.raw == hit &&
                     __atomic_load_n(&hos_rules_life_table, __ATOMIC_RELAXED);
    last.set = 0;
    return mine ? last.ruled : hit;
}

/* (the site's inline C, for a write that lowers a life while a table is published: nx2/hooks.py life_rules_hit) The life
   to write: next as the game had it, unless a rule applies. target: the life component; life: the address the game
   writes, which must be the component's life (the compare-and-swap writes other fields too). An actor whose type cannot
   be read (a record mid-change) is left as the game had it: never taken for another actor */
uint32_t hos_rules_life(Ctx *c, const void *table, uint64_t target, uint64_t life, uint32_t old, uint32_t next,
                        uint32_t hit) {
    (void)c;
    const LifeTable *t = (const LifeTable *)table;
    last.set = 0;
    if (!t || next >= old || !hit) return next;
    uint64_t at = 0, vtable = 0;
    if (!game_peek_at(target, GAME_LIFE_CURRENT_AT, &at, 8) || !at || at > UINT64_MAX - 8 || life != at + 8) return next;
    uint8_t flags = 0;
    const int from = game_peek_at(target, GAME_LIFE_FROM_PLAYER_AT, &flags, 1)
                         ? ((flags & 1) ? GAME_RULE_FROM_PLAYER : GAME_RULE_FROM_OTHER) : -1;
    uint32_t out = next, ruled = hit;
    char name[GAME_RULE_TYPE_NAME];
    const uint32_t type = game_life_type(target, name, sizeof name);
    /* Link: his component's class, and its resource named "Player" (host/hos_main.c hos_oot_is_player reads the same) */
    const int player = type && game_peek(target, &vtable, 8) && vtable == GAME_LIFE_VTABLE && !strcmp(name, "Player");
    if (type && (player ? t->taken : t->dealt)) {
        uint64_t maxp = 0;
        int32_t max = 0;
        const int64_t cap = game_peek_at(target, GAME_LIFE_MAX_AT, &maxp, 8) && maxp && game_peek_at(maxp, 8, &max, 4) &&
                                    max >= 0 ? (int64_t)max : -1;
        const int64_t q = game_rules_hit(t->rules, (int)t->n, player, type, from, hit);
        if (q >= 0) {   /* (no rule matched: the game's life, and the Debug tab scales the game's hit) */
            /* (the ruled hit itself, whole even when lethal, for the Debug tab's guard that follows: hos_rules_hit) */
            last.target = target, last.old = old, last.raw = hit, last.ruled = q > UINT32_MAX ? UINT32_MAX : (uint32_t)q;
            last.set = 1;
            ruled = last.ruled;
            out = game_rules_life_apply(t->rules, (int)t->n, player, type, from, old, next, hit, cap);
        }
    }
    /* (actors.damaged: an actor whose type cannot be read is noted all the same; the list names it, or leaves it out) */
    if (t->record) note_damage(target, old, out, ruled, from);
    return out;
}

/* ---- rules.actorLife (rules.h): the maximum when the game sets a life component up ---- */

int64_t game_rules_spawn_max(const GameLifeRule *rules, int n, uint32_t type, uint32_t max) {
    if (!rules || n <= 0) return -1;
    int any = 0, has_lo = 0, has_hi = 0;
    double h = (double)max;
    int64_t add = 0, lo = 0, hi = 0;
    for (int i = 0; i < n; i++) {
        const GameLifeRule *r = &rules[i];
        if (r->side != GAME_RULE_SPAWN) continue;
        if (r->has_target && (!type || r->target_hash != type)) continue;
        any = 1;
        if (r->has_scale) h *= r->scale;
        if (r->has_add) add += r->add;
        if (r->has_min && (!has_lo || r->min > lo)) lo = r->min, has_lo = 1;
        if (r->has_max && (!has_hi || r->max < hi)) hi = r->max, has_hi = 1;
    }
    if (!any) return -1;
    if (!(h >= 0)) h = 0;
    if (h > 1099511627776.0) h = 1099511627776.0;
    int64_t q = (int64_t)floor(h + 0.5) + add;
    if (has_lo && q < lo) q = lo;
    if (has_hi && q > hi) q = hi;
    if (q < 1) q = 1;                 /* (an actor with health keeps some: a defeat is the game's) */
    if (q > INT32_MAX) q = INT32_MAX;
    return q;
}

/* the maximum the rules made on this thread, for the life's store that follows in the same call (hos_rules_spawn_life) */
static _Thread_local struct { uint64_t target; uint32_t ruled; int set; } spawned;

/* the component and its cell: the cell is the component's own (at +0x1c18 for the maximum, +0x1c10 for the life); its
   type, never Link's */
static uint32_t spawn_type(uint64_t target, uint64_t cell, uint64_t at) {
    uint64_t p = 0, vtable = 0;
    if (!game_peek_at(target, at, &p, 8) || !p || p != cell) return 0;
    char name[GAME_RULE_TYPE_NAME];
    const uint32_t type = game_life_type(target, name, sizeof name);
    if (!type || (game_peek(target, &vtable, 8) && vtable == GAME_LIFE_VTABLE && !strcmp(name, "Player"))) return 0;
    return type;
}

uint32_t hos_rules_spawn_max(Ctx *c, const void *table, uint64_t target, uint64_t cell, uint32_t value) {
    (void)c;
    const SpawnTable *t = (const SpawnTable *)table;
    spawned.set = 0;
    if (!t || !t->n || (int32_t)value < 1) return value;   /* (no maximum of its own: left as the game has it) */
    const uint32_t type = spawn_type(target, cell, GAME_LIFE_MAX_AT);
    if (!type) return value;
    const int64_t q = game_rules_spawn_max(t->rules, (int)t->n, type, value);
    if (q < 0) return value;
    spawned.target = target, spawned.ruled = (uint32_t)q, spawned.set = 1;
    return (uint32_t)q;
}

uint32_t hos_rules_spawn_life(Ctx *c, const void *table, uint64_t target, uint64_t cell, uint32_t value) {
    (void)c, (void)table;
    const int mine = spawned.set && spawned.target == target;
    spawned.set = 0;
    /* (the default path loads the life from the maximum the rule just stored: equal, left; a life of the placement's own
       above the new maximum is held to it; one at or below, and a life of 0, are the game's) */
    if (!mine || (int32_t)value <= (int32_t)spawned.ruled || !spawn_type(target, cell, GAME_LIFE_CURRENT_AT)) return value;
    return spawned.ruled;
}
