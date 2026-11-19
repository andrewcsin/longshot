/* The module longshot/rules (modapi/schema/rules.toml, rules.damageTaken.toml, rules.damageDealt.toml): data rules, the
   spec's 8.2. A rule is a value the mod gives once; the host keeps every running mod's rules here and, at the frame's
   serial point after `update`, makes them into one table the game applies in C on its own threads (host/game/rules.h).
   No script runs where a rule applies, and a rule holds no function.

   The table is made only when something changed: a rule added or removed this frame, or a mod with rules gone. Its order
   is the mods' load order (modrt_running), then the order each mod added its rules: rules.h says how they combine. While
   no mod ever set a rule nothing is published and the game's sites cost one load (parity gate 5); when the last rule
   goes the table is taken back (NULL), and the sites cost one load again.

   A rule's handle is (slot + 1, the slot's use): a removed rule's handle stays stale for good, and a mod can remove only
   its own (another mod's handle never reaches it: handles do not cross between mods, and the owner is checked). */
#include "modrt_internal.h"

#include <math.h>
#include <string.h>

#include "game/flags.h"
#include "game/rules.h"

#define RULES_MAX 1024     /* every mod's together */
#define RULES_PER_MOD 64   /* (DamageRules.add's doc) */
#define RULE_LIMIT 1000    /* the most a scale, an add, a min or a max may be (the schema's docs) */
#define TYPE_MAX 63        /* an actor type's name, in bytes */

typedef struct {
    ModRt *mod;            /* NULL: the slot is free */
    uint64_t order;        /* when it was added: its place among its mod's rules */
    GameLifeRule rule;
} Slot;

static Slot slots[RULES_MAX];
static uint32_t uses[RULES_MAX];   /* (each slot's generation: a handle's) */
static uint64_t added;
static int dirty;

static int mod_rules(const ModRt *m) {
    int n = 0;
    for (int i = 0; i < RULES_MAX; i++) n += slots[i].mod == m;
    return n;
}

/* an actor type's name: a word of letters, digits and _, as the game names its actors (game_life_type reads no other) */
static int type_name_ok(lsapi_str s) {
    if (!s.len || s.len > TYPE_MAX) return 0;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

lsapi_status lsapi_impl_damage_rules_add(lsapi_ctx *ctx, lsapi_damage_rules_binding binding, const lsapi_damage_rule *r,
                                         lsapi_handle *out) {
    GameLifeRule g;
    memset(&g, 0, sizeof g);
    g.side = binding == LSAPI_DAMAGE_RULES_RULES_DAMAGE_TAKEN ? GAME_RULE_TAKEN : GAME_RULE_DEALT;
    if (r->has_scale) {
        if (!(r->scale >= 0 && r->scale <= RULE_LIMIT)) {
            modrt_message(ctx, "a rule's scale is 0 to %d, not %g", RULE_LIMIT, r->scale);
            return LSAPI_E_ARGUMENT;
        }
        g.has_scale = 1, g.scale = r->scale;
    }
    if (r->has_add) {
        if (r->add < -RULE_LIMIT || r->add > RULE_LIMIT) {
            modrt_message(ctx, "a rule's add is -%d to %d, not %lld", RULE_LIMIT, RULE_LIMIT, (long long)r->add);
            return LSAPI_E_ARGUMENT;
        }
        g.has_add = 1, g.add = (int32_t)r->add;
    }
    if (r->has_min) {
        if (r->min < 0 || r->min > RULE_LIMIT) {
            modrt_message(ctx, "a rule's min is 0 to %d, not %lld", RULE_LIMIT, (long long)r->min);
            return LSAPI_E_ARGUMENT;
        }
        g.has_min = 1, g.min = (int32_t)r->min;
    }
    if (r->has_max) {
        if (r->max < 0 || r->max > RULE_LIMIT) {
            modrt_message(ctx, "a rule's max is 0 to %d, not %lld", RULE_LIMIT, (long long)r->max);
            return LSAPI_E_ARGUMENT;
        }
        g.has_max = 1, g.max = (int32_t)r->max;
    }
    if (r->has_where) {
        const lsapi_damage_where *w = &r->where;
        if (w->has_target) {
            if (!type_name_ok(w->target)) {
                modrt_message(ctx, "a rule's where.target is an actor's type, a word of up to %d letters, digits and _ "
                              "(as `Enemy_Octorok`)", TYPE_MAX);
                return LSAPI_E_ARGUMENT;
            }
            g.has_target = 1, g.target_hash = game_flag_hash(w->target.ptr, w->target.len);
        }
        if (w->has_source_kind) {
            g.has_source_kind = 1;
            g.source_kind = w->source_kind == LSAPI_DAMAGE_SOURCE_KIND_PLAYER ? GAME_RULE_FROM_PLAYER : GAME_RULE_FROM_OTHER;
        }
        if (w->has_damage) {
            const lsapi_damage_range *d = &w->damage;
            if ((d->has_min && (d->min < 0 || d->min > INT32_MAX)) || (d->has_max && (d->max < 0 || d->max > INT32_MAX))) {
                modrt_message(ctx, "a rule's where.damage is a range of hits from 0, in quarter hearts");
                return LSAPI_E_ARGUMENT;
            }
            if (d->has_min) g.has_damage_min = 1, g.damage_min = (int32_t)d->min;
            if (d->has_max) g.has_damage_max = 1, g.damage_max = (int32_t)d->max;
        }
    }
    if (mod_rules(ctx->mod) >= RULES_PER_MOD) {
        modrt_message(ctx, "a mod may have %d rules at once (remove one first)", RULES_PER_MOD);
        return LSAPI_E_LIMIT;
    }
    int slot = 0;
    while (slot < RULES_MAX && slots[slot].mod) slot++;
    if (slot == RULES_MAX) {
        modrt_message(ctx, "the mods together have %d rules: no more can be added now", RULES_MAX);
        return LSAPI_E_LIMIT;
    }
    slots[slot] = (Slot){ctx->mod, ++added, g};
    if (!++uses[slot]) uses[slot] = 1;
    dirty = 1;
    out->id = (uint32_t)slot + 1;
    out->generation = uses[slot];
    return LSAPI_OK;
}

lsapi_status lsapi_impl_rules_remove(lsapi_ctx *ctx, lsapi_handle rule, bool *out) {
    const uint32_t slot = rule.id - 1;
    *out = false;
    if (rule.id && slot < RULES_MAX && slots[slot].mod == ctx->mod && uses[slot] == rule.generation) {
        slots[slot].mod = NULL;
        dirty = 1;
        *out = true;
    }
    return LSAPI_OK;
}

void modrt_rules_mod_gone(ModRt *m) {
    for (int i = 0; i < RULES_MAX; i++)
        if (slots[i].mod == m) slots[i].mod = NULL, dirty = 1;
}

void modrt_rules_frame(void) {
    if (!dirty) return;
    static GameLifeRule table[RULES_MAX];
    static int order[RULES_MAX];
    int n = 0;
    for (int k = 0; k < modrt_nrunning; k++) {
        const ModRt *m = modrt_running[k];
        if (m->stopped) continue;   /* (a stopped mod's rules go now; its runtime, and the slots, at the reap) */
        int first = n;
        for (int i = 0; i < RULES_MAX; i++)
            if (slots[i].mod == m) order[n++] = i;
        /* its own in the order it added them (a few dozen at most: an insertion sort) */
        for (int a = first + 1; a < n; a++)
            for (int b = a; b > first && slots[order[b]].order < slots[order[b - 1]].order; b--) {
                const int t = order[b];
                order[b] = order[b - 1], order[b - 1] = t;
            }
    }
    for (int i = 0; i < n; i++) table[i] = slots[order[i]].rule;
    /* (not published: out of memory; tried again next frame. A stopped mod's rules, left out above, stay in their slots
       until its runtime is reaped, which frees them and makes the same table again) */
    if (game_rules_life_set(table, n)) dirty = 0;
}
