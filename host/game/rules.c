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

/* the table the sites read (host/game/sites.def's HOS_TABLE line): NULL while no mod has a rule */
const void *volatile hos_rules_life_table;

typedef struct {
    uint32_t n, taken, dealt, pad;   /* (taken, dealt: how many rules of each side, so a hit of the other side looks no further) */
    GameLifeRule rules[];
} LifeTable;

unsigned game_rules_features(void) {
    if (hos_game_is_mkw()) return 0;
    return game_has(GAME_RULES_LIFE_APPLY) ? 1u : 0u;
}

int game_rules_life_set(const GameLifeRule *rules, int n) {
    if (n <= 0 || !rules) return hos_table_publish("rules.life", NULL);
    LifeTable *t = (LifeTable *)malloc(sizeof *t + sizeof *rules * (size_t)n);
    if (!t) return 0;
    t->n = (uint32_t)n, t->taken = t->dealt = t->pad = 0;
    memcpy(t->rules, rules, sizeof *rules * (size_t)n);
    for (int i = 0; i < n; i++) {
        if (t->rules[i].side == GAME_RULE_TAKEN) t->taken++;
        else t->dealt++;
    }
    if (hos_table_publish("rules.life", t)) return 1;
    free(t);   /* (never published: no reader can hold it) */
    return 0;
}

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
    char name[GAME_RULE_TYPE_NAME];
    const uint32_t type = game_life_type(target, name, sizeof name);
    if (!type) return next;
    /* Link: his component's class, and its resource named "Player" (host/hos_main.c hos_oot_is_player reads the same) */
    const int player = game_peek(target, &vtable, 8) && vtable == GAME_LIFE_VTABLE && !strcmp(name, "Player");
    if (player ? !t->taken : !t->dealt) return next;
    uint8_t flags = 0;
    const int from = game_peek_at(target, GAME_LIFE_FROM_PLAYER_AT, &flags, 1)
                         ? ((flags & 1) ? GAME_RULE_FROM_PLAYER : GAME_RULE_FROM_OTHER) : -1;
    uint64_t maxp = 0;
    int32_t max = 0;
    const int64_t cap = game_peek_at(target, GAME_LIFE_MAX_AT, &maxp, 8) && maxp && game_peek_at(maxp, 8, &max, 4) && max >= 0
                            ? (int64_t)max : -1;
    const int64_t q = game_rules_hit(t->rules, (int)t->n, player, type, from, hit);
    if (q < 0) return next;   /* (no rule matched: the game's life, and the Debug tab scales the game's hit) */
    /* (the ruled hit itself, whole even when lethal, for the Debug tab's guard that follows: hos_rules_hit) */
    last.target = target, last.old = old, last.raw = hit, last.ruled = q > UINT32_MAX ? UINT32_MAX : (uint32_t)q;
    last.set = 1;
    return game_rules_life_apply(t->rules, (int)t->n, player, type, from, old, next, hit, cap);
}
