/* The module longshot/rules (modapi/schema/rules.toml, rules.damageTaken.toml, rules.damageDealt.toml): data rules, the
   spec's 8.2. A rule is a value the mod gives once; the host keeps every running mod's rules here and, at the frame's
   serial point after `update`, makes them into one table the game applies in C on its own threads (host/game/rules.h).
   No script runs where a rule applies, and a rule holds no function.

   The table is made only when something changed: a rule added or removed this frame, or a mod with rules gone. Its order
   is the mods' load order (modrt_running), then the order each mod added its rules: rules.h says how they combine. While
   no mod ever set a rule nothing is published and the game's sites cost one load (parity gate 5); when the last rule
   goes the table is taken back (NULL), and the sites cost one load again.

   A rule's handle is (slot + 1, the slot's use): a removed rule's handle stays stale for good, and a mod can remove only
   its own (another mod's handle never reaches it: handles do not cross between mods, and the owner is checked).

   Rewards (rules.rewards, what a placement gives: host/game/rewards.h) are kept beside them, their handles' ids above
   REWARD_HANDLES so rules.remove tells the two apart. A mod's first reward takes the claim items.rewards (ClaimError when
   another mod holds it or declares it), its last one removed gives it back, and the claim goes with the mod. Their
   table is the holder's rewards in the order added (a later reward for the same place wins), made when one was added or
   removed, at the same point as the damage rules'. */
#include "modrt_internal.h"

#include <math.h>
#include <string.h>

#include "game/flags.h"
#include "game/items.h"
#include "game/rewards.h"
#include "game/skips.h"
#include "game/rules.h"

#define RULES_MAX 1024     /* every mod's together */
#define RULES_PER_MOD 64   /* (DamageRules.add's doc) */
#define RULE_LIMIT 1000    /* the most a scale, an add, a min or a max may be (the schema's docs) */
#define TYPE_MAX 63        /* an actor type's name, in bytes */
#define REWARD_HANDLES_FIRST 0x100000u   /* (rewards' handle ids are above it: REWARD_HANDLES below) */
#define SKIP_HANDLES_FIRST 0x200000u     /* (skips' handle ids are above it: rules.skips below) */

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

/* a rule checked: into a free slot, the mod's at most RULES_PER_MOD of every kind, RULES_MAX in all */
static lsapi_status add_rule(lsapi_ctx *ctx, const GameLifeRule *g, lsapi_handle *out) {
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
    slots[slot] = (Slot){ctx->mod, ++added, *g};
    if (!++uses[slot]) uses[slot] = 1;
    dirty = 1;
    out->id = (uint32_t)slot + 1;
    out->generation = uses[slot];
    return LSAPI_OK;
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
    return add_rule(ctx, &g, out);
}

/* rules.actorLife.add: the same slots and table order as the damage rules, side GAME_RULE_SPAWN (host/game/rules.h: the
   game's side keeps them in a table of their own) */
lsapi_status lsapi_impl_rules_actor_life_add(lsapi_ctx *ctx, const lsapi_actor_life_rule *r, lsapi_handle *out) {
    GameLifeRule g;
    memset(&g, 0, sizeof g);
    g.side = GAME_RULE_SPAWN;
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
        if (r->min < 1 || r->min > RULE_LIMIT) {
            modrt_message(ctx, "an actor-life rule's min is 1 to %d, not %lld", RULE_LIMIT, (long long)r->min);
            return LSAPI_E_ARGUMENT;
        }
        g.has_min = 1, g.min = (int32_t)r->min;
    }
    if (r->has_max) {
        if (r->max < 1 || r->max > RULE_LIMIT) {
            modrt_message(ctx, "an actor-life rule's max is 1 to %d, not %lld", RULE_LIMIT, (long long)r->max);
            return LSAPI_E_ARGUMENT;
        }
        g.has_max = 1, g.max = (int32_t)r->max;
    }
    if (r->has_where && r->where.has_target) {
        if (!type_name_ok(r->where.target)) {
            modrt_message(ctx, "a rule's where.target is an actor's type, a word of up to %d letters, digits and _ "
                          "(as `Enemy_Octorok`)", TYPE_MAX);
            return LSAPI_E_ARGUMENT;
        }
        g.has_target = 1, g.target_hash = game_flag_hash(r->where.target.ptr, r->where.target.len);
    }
    return add_rule(ctx, &g, out);
}

static int reward_remove(ModRt *m, lsapi_handle rule);
static void rewards_mod_gone(ModRt *m);
static void rewards_frame(void);
static int skip_remove(ModRt *m, lsapi_handle rule);
static void skips_mod_gone(ModRt *m);
static void skips_frame(void);

lsapi_status lsapi_impl_rules_remove(lsapi_ctx *ctx, lsapi_handle rule, bool *out) {
    const uint32_t slot = rule.id - 1;
    *out = false;
    if (rule.id > SKIP_HANDLES_FIRST) {
        *out = skip_remove(ctx->mod, rule);
        return LSAPI_OK;
    }
    if (rule.id > REWARD_HANDLES_FIRST) {
        *out = reward_remove(ctx->mod, rule);
        return LSAPI_OK;
    }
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
    rewards_mod_gone(m);
    skips_mod_gone(m);
}

void modrt_rules_frame(void) {
    rewards_frame();
    skips_frame();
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

/* ---- rewards (rules.rewards) ---- */

#define REWARD_HANDLES REWARD_HANDLES_FIRST   /* (a reward's handle id: REWARD_HANDLES + its slot + 1) */
#define REWARDS_MAX GAME_REWARDS_MAX
#define REWARD_CLAIM "items.rewards"

typedef struct {
    ModRt *mod;   /* NULL: free */
    uint64_t order;
    GameReward reward;
    int gift;     /* an event's give (g), not a placement's drop (reward) */
    GameGift g;
} RewardSlot;

static RewardSlot rewards[REWARDS_MAX];
static uint32_t reward_uses[REWARDS_MAX];
static int rewards_dirty, rewards_published;

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* a location as items.checked names it ("map/id"), or its id alone: the id, 0 when it is not one */
static uint64_t location_id(lsapi_str s) {
    size_t at = 0;
    for (size_t i = 0; i < s.len; i++)
        if (s.ptr[i] == '/') at = i + 1;
    if (s.len - at != 16) return 0;
    for (size_t i = 0; i + 1 < at; i++) {   /* (the map: a word of letters, digits and _, as the game names maps) */
        const char c = s.ptr[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    uint64_t id = 0;
    for (size_t i = at; i < s.len; i++) {
        const int d = hex_digit(s.ptr[i]);
        if (d < 0) return 0;
        id = id << 4 | (uint64_t)d;
    }
    return id;
}

static int mod_rewards(const ModRt *m) {
    int n = 0;
    for (int i = 0; i < REWARDS_MAX; i++) n += rewards[i].mod == m;
    return n;
}

static int name_ok(lsapi_str s, size_t cap) {   /* (a map's name: letters, digits and _) */
    if (!s.len || s.len >= cap) return 0;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

lsapi_status lsapi_impl_rules_rewards_add(lsapi_ctx *ctx, const lsapi_reward_rule *r, lsapi_handle *out) {
    const int gift = r->has_where && r->where.has_gives;
    if (!r->has_where || (!r->where.has_location && !gift) || (r->where.has_location && gift) || !r->has_give ||
        !r->give.has_item || (!gift && (r->where.has_map || r->where.has_giver))) {
        modrt_message(ctx, "a reward is { where: { location } or { gives, map?, giver? }, give: { item } }");
        return LSAPI_E_ARGUMENT;
    }
    GameGift g;
    memset(&g, 0, sizeof g);
    if (gift) {
        const lsapi_str gv = r->where.gives;
        if (!gv.len || gv.len >= GAME_REWARD_ITEM || !game_item_name_ok(gv.ptr, gv.len)) {
            modrt_message(ctx, "a reward's where.gives is an item by its actor's name (as Item_Melody_SariaSong)");
            return LSAPI_E_ARGUMENT;
        }
        memcpy(g.gives, gv.ptr, gv.len);
        if (r->where.has_map) {
            if (!name_ok(r->where.map, GAME_GIFT_MAP)) {
                modrt_message(ctx, "a reward's where.map is a map's name (as state().map gives it)");
                return LSAPI_E_ARGUMENT;
            }
            memcpy(g.map, r->where.map.ptr, r->where.map.len);
        }
        if (r->where.has_giver && !(g.giver = location_id(r->where.giver))) {
            modrt_message(ctx, "a reward's where.giver is a placement's id (16 hex digits, not all 0)");
            return LSAPI_E_ARGUMENT;
        }
    }
    const uint64_t id = gift ? 0 : location_id(r->where.location);
    if (!gift && !id) {
        modrt_message(ctx, "a reward's where.location is a place as items.checked names it (map/id: the id 16 hex digits, "
                      "not all 0), or its id alone");
        return LSAPI_E_ARGUMENT;
    }
    const lsapi_str item = r->give.item;
    if (!item.len || item.len >= GAME_REWARD_ITEM || !game_item_name_ok(item.ptr, item.len)) {
        modrt_message(ctx, "a reward's give.item is an item by its actor's name (as Item_Bomb), up to %d bytes",
                      GAME_REWARD_ITEM - 1);
        return LSAPI_E_ARGUMENT;
    }
    const int have = mod_rewards(ctx->mod);
    if (have >= REWARDS_MAX) {
        modrt_message(ctx, "a mod may have %d rewards at once (remove one first)", REWARDS_MAX);
        return LSAPI_E_LIMIT;
    }
    int slot = 0;
    while (slot < REWARDS_MAX && rewards[slot].mod) slot++;
    if (slot == REWARDS_MAX) {   /* (another mod's are gone at its reap: the claim makes one holder) */
        modrt_message(ctx, "no room for another reward now");
        return LSAPI_E_LIMIT;
    }
    if (!have) {   /* (the mod's first: the claim, once) */
        char holder[136];
        if (!modrt_claim_take(ctx->mod, REWARD_CLAIM, holder, sizeof holder)) {
            modrt_message(ctx, "the claim \"" REWARD_CLAIM "\" is %s's: one mod at a time sets what places give", holder);
            modrt_error_fields(ctx, REWARD_CLAIM, holder);
            return LSAPI_E_CLAIM;
        }
    }
    RewardSlot *s = &rewards[slot];
    memset(s, 0, sizeof *s);
    s->mod = ctx->mod, s->order = ++added;
    s->reward.id = id;
    memcpy(s->reward.item, item.ptr, item.len);
    if (gift) s->gift = 1, s->g = g, memcpy(s->g.item, item.ptr, item.len);
    if (!++reward_uses[slot]) reward_uses[slot] = 1;
    rewards_dirty = 1;
    out->id = REWARD_HANDLES + (uint32_t)slot + 1;
    out->generation = reward_uses[slot];
    return LSAPI_OK;
}

/* (rules.remove, for a reward's handle) */
static int reward_remove(ModRt *m, lsapi_handle rule) {
    const uint32_t slot = rule.id - REWARD_HANDLES - 1;
    if (slot >= REWARDS_MAX || rewards[slot].mod != m || reward_uses[slot] != rule.generation) return 0;
    rewards[slot].mod = NULL;
    rewards_dirty = 1;
    if (!mod_rewards(m)) modrt_claim_release(m, REWARD_CLAIM);   /* (its last: the claim given back) */
    return 1;
}

static void rewards_mod_gone(ModRt *m) {
    for (int i = 0; i < REWARDS_MAX; i++)
        if (rewards[i].mod == m) rewards[i].mod = NULL, rewards_dirty = 1;
}

/* the running mods' rewards, in load order then the order added (one mod holds the claim: in practice its own), to the
   game's table; nothing while no reward was ever set */
static void rewards_frame(void) {
    static unsigned told;   /* (the drops rewarded so far, said as they grow: a run's first sign the sites work) */
    if (rewards_published && game_rewards_given() != told) {
        told = game_rewards_given();
        hos_log_at(MODRT_LOG_INFO, "script runtime: %u placements' drops rewarded so far", told);
    }
    if (!rewards_dirty) return;
    static GameReward table[REWARDS_MAX];
    static int order[REWARDS_MAX];
    int n = 0;
    for (int k = 0; k < modrt_nrunning; k++) {
        const ModRt *m = modrt_running[k];
        if (m->stopped) continue;
        const int first = n;
        for (int i = 0; i < REWARDS_MAX; i++)
            if (rewards[i].mod == m) order[n++] = i;
        for (int a = first + 1; a < n; a++)   /* (by when added: a shell sort would do; the table is made rarely) */
            for (int b = a; b > first && rewards[order[b]].order < rewards[order[b - 1]].order; b--) {
                const int t = order[b];
                order[b] = order[b - 1], order[b - 1] = t;
            }
    }
    if (!n && !rewards_published) {
        rewards_dirty = 0;
        return;
    }
    static GameGift gifts[REWARDS_MAX];
    int nd = 0, ng = 0;
    for (int i = 0; i < n; i++) {
        if (rewards[order[i]].gift) gifts[ng++] = rewards[order[i]].g;
        else table[nd++] = rewards[order[i]].reward;
    }
    /* (the gifts' table only once a gift was ever added: a mod of drops alone publishes none, gate 5) */
    static int gifts_published;
    const int gifts_ok = !ng && !gifts_published ? 1 : game_gifts_set(gifts, ng);
    if (gifts_ok) gifts_published = ng > 0;
    if (game_rewards_set(table, nd) && gifts_ok) rewards_dirty = 0, rewards_published = n > 0;
}

/* ---- skipped events (rules.skips) ---- */

#define SKIPS_PER_MOD 64
#define SKIPS_MAX GAME_SKIPS_MAX

typedef struct {
    ModRt *mod;   /* NULL: free */
    char event[GAME_SKIP_NAME];
} SkipSlot;

static SkipSlot skips[SKIPS_MAX];
static uint32_t skip_uses[SKIPS_MAX];
static int skips_dirty, skips_published;

lsapi_status lsapi_impl_rules_skips_add(lsapi_ctx *ctx, const lsapi_skip_rule *r, lsapi_handle *out) {
    const lsapi_str e = r->has_event ? r->event : (lsapi_str){"", 0};
    int ok = e.len > 0 && e.len < GAME_SKIP_NAME;
    for (size_t i = 0; ok && i < e.len; i++) {
        const char c = e.ptr[i];
        ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    }
    if (!ok) {
        modrt_message(ctx, "a skip is { event }: the event's name, 1 to %d letters, digits and _", GAME_SKIP_NAME - 1);
        return LSAPI_E_ARGUMENT;
    }
    int have = 0, slot = -1;
    for (int i = 0; i < SKIPS_MAX; i++) {
        have += skips[i].mod == ctx->mod;
        if (slot < 0 && !skips[i].mod) slot = i;
    }
    if (have >= SKIPS_PER_MOD || slot < 0) {
        modrt_message(ctx, have >= SKIPS_PER_MOD ? "a mod may skip %d events at once (remove one first)"
                                                 : "no room for another skip now (%d mods' skips at most)", SKIPS_PER_MOD);
        return LSAPI_E_LIMIT;
    }
    memset(&skips[slot], 0, sizeof skips[slot]);
    skips[slot].mod = ctx->mod;
    memcpy(skips[slot].event, e.ptr, e.len);
    if (!++skip_uses[slot]) skip_uses[slot] = 1;
    skips_dirty = 1;
    out->id = SKIP_HANDLES_FIRST + (uint32_t)slot + 1;
    out->generation = skip_uses[slot];
    return LSAPI_OK;
}

static int skip_remove(ModRt *m, lsapi_handle rule) {
    const uint32_t slot = rule.id - SKIP_HANDLES_FIRST - 1;
    if (slot >= SKIPS_MAX || skips[slot].mod != m || skip_uses[slot] != rule.generation) return 0;
    skips[slot].mod = NULL;
    skips_dirty = 1;
    return 1;
}

static void skips_mod_gone(ModRt *m) {
    for (int i = 0; i < SKIPS_MAX; i++)
        if (skips[i].mod == m) skips[i].mod = NULL, skips_dirty = 1;
}

/* the running mods' skips, each name once, to the game's table; nothing while no skip was ever added */
static void skips_frame(void) {
    if (!skips_dirty) return;
    static char table[SKIPS_MAX][GAME_SKIP_NAME];
    int n = 0;
    for (int i = 0; i < SKIPS_MAX; i++) {
        if (!skips[i].mod || skips[i].mod->stopped) continue;
        int seen = 0;
        for (int k = 0; k < n && !seen; k++) seen = !strcmp(table[k], skips[i].event);
        if (!seen) memcpy(table[n++], skips[i].event, GAME_SKIP_NAME);
    }
    if (!n && !skips_published) {
        skips_dirty = 0;
        return;
    }
    if (game_skips_set((const char (*)[GAME_SKIP_NAME])table, n)) skips_dirty = 0, skips_published = n > 0;
}
