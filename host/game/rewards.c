/* What a placement gives (rewards.h): the table the sites rewards.drop and rewards.dropOther read, and the C they call
   while one is published (hos_rewards_drop). How the drop was found: docs/dev/reference/items.md. */
#include "../hos.h"
#include "flags.h"
#include "game.h"
#include "rewards.h"
#include "sites.h"
#include <stdlib.h>
#include <string.h>

/* the table the sites read (host/game/sites.def's HOS_TABLE line): NULL while no mod has a reward */
const void *volatile hos_rewards_drop_table;

typedef struct {
    uint32_t n, pad;
    GameReward r[];   /* (sorted by id, one an id: the sites' binary search) */
} RewardTable;

static volatile uint32_t given;

unsigned game_rewards_features(void) {
    if (hos_game_is_mkw()) return 0;
    return game_has(GAME_REWARDS_DROP_READ) ? 1u : 0u;
}

unsigned game_rewards_given(void) { return __atomic_load_n(&given, __ATOMIC_RELAXED); }

typedef struct {
    GameReward r;
    int at;   /* (its place in the rules given: the same id's later rule wins) */
} Ranked;

static int by_id(const void *a, const void *b) {
    const Ranked *x = (const Ranked *)a, *y = (const Ranked *)b;
    if (x->r.id != y->r.id) return x->r.id < y->r.id ? -1 : 1;
    return x->at < y->at ? -1 : x->at > y->at;
}

int game_rewards_set(const GameReward *rewards, int n) {
    if (n <= 0 || !rewards) return hos_table_publish("rewards.drop", NULL);
    if (n > GAME_REWARDS_MAX) n = GAME_REWARDS_MAX;
    RewardTable *t = (RewardTable *)malloc(sizeof *t + sizeof *rewards * (size_t)n);
    if (!t) return 0;
    memcpy(t->r, rewards, sizeof *rewards * (size_t)n);
    for (int i = 0; i < n; i++) t->r[i].item[GAME_REWARD_ITEM - 1] = 0;
    Ranked *k = (Ranked *)malloc(sizeof *k * (size_t)n);
    if (!k) {
        free(t);
        return 0;
    }
    for (int i = 0; i < n; i++) k[i].r = t->r[i], k[i].at = i;
    qsort(k, (size_t)n, sizeof *k, by_id);
    uint32_t m = 0;
    for (int i = 0; i < n; i++) {
        if (!k[i].r.id) continue;
        if (m && t->r[m - 1].id == k[i].r.id) t->r[m - 1] = k[i].r;   /* (a later rule for the same place wins) */
        else t->r[m++] = k[i].r;
    }
    free(k);
    t->n = m, t->pad = 0;
    if (!m) {
        free(t);
        return hos_table_publish("rewards.drop", NULL);
    }
    if (hos_table_publish("rewards.drop", t)) return 1;
    free(t);   /* (never published: no site can hold it) */
    return 0;
}

uint64_t game_actor_placement_id(uint64_t actor) {
    uint64_t record = 0, id = 0;
    uint32_t flags = 0;
    if (!actor || !game_peek(actor + GAME_ACTOR_PLACEMENT_AT, &record, 8) || !record ||
        !game_peek(record + GAME_PLACEMENT_FLAGS_AT, &flags, 4) || !(flags & GAME_PLACEMENT_SAVED) ||
        !game_peek(record + GAME_PLACEMENT_ID_AT, &id, 8))
        return 0;
    return id;
}

void hos_rewards_drop(Ctx *c, const void *table, uint64_t drop, uint64_t info) {
    (void)c;
    const RewardTable *t = (const RewardTable *)table;
    uint64_t actor = 0;
    if (!t || !t->n || !info || !game_peek(info + GAME_DROP_INFO_ACTOR_AT, &actor, 8)) return;
    const uint64_t id = game_actor_placement_id(actor);
    if (!id) return;
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (t->r[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= t->n || t->r[lo].id != id) return;
    const GameReward *r = &t->r[lo];
    uint64_t buf = 0;
    int32_t cap = 0;
    const size_t len = strlen(r->item);
    if (!len || !game_peek(drop + GAME_DROP_NAME_AT, &buf, 8) || !buf || !game_peek(drop + GAME_DROP_NAME_CAP_AT, &cap, 4) ||
        cap < 1 || len + 1 > (size_t)cap)
        return;   /* (no buffer, or one too small for the name: the game's drop, never a cut name) */
    char *to = (char *)hos_guest_range(buf, len + 1);
    if (!to) return;
    memcpy(to, r->item, len + 1);
    HOS_WRITTEN(to, len + 1);
    __atomic_add_fetch(&given, 1, __ATOMIC_RELAXED);
}
