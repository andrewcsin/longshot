/* The answers mods give to the game's behaviour-tree queries (queries.h): one table a query, built whole by the main
   thread and published with one exchange (host/game/sites.h hos_table_publish), read by the query's site. */
#include "../hos.h"
#include "queries.h"
#include "actors.h"
#include "flags.h"
#include "game.h"
#include "sites.h"

#include <stdlib.h>
#include <string.h>

/* the tables the sites read (host/game/sites.def's HOS_TABLE lines): NULL while no mod answers */
const void *volatile hos_query_dead_table;
const void *volatile hos_query_thrown_table;
const void *volatile hos_query_put_table;

static const char *const table_names[GAME_QUERY_COUNT] = {"actors.answers.isDead", "actors.answers.isThrown",
                                                         "actors.answers.isPutAway"};
static const uint64_t query_fns[GAME_QUERY_COUNT] = {GAME_QUERY_DEAD_FN, GAME_QUERY_THROWN_FN, GAME_QUERY_PUT_FN};

typedef struct { uint64_t actor, components; uint32_t value, pad; } AnswerEntry;
typedef struct {
    uint32_t n, query;   /* (query: GAME_QUERY_*, for the sites' counts) */
    AnswerEntry e[];
} AnswerTable;

/* what the sites met while a table was up (on the game's threads, relaxed): for the log, game_queries_counts */
static GameQueryCounts site_counts[GAME_QUERY_COUNT];

/* what each table holds now (main thread), to publish nothing when a frame answers as the last did */
static AnswerEntry last[GAME_QUERY_COUNT][GAME_QUERY_ANSWERS_MAX];
static int nlast[GAME_QUERY_COUNT];
static int published[GAME_QUERY_COUNT];

unsigned game_queries_features(void) {
    if (hos_game_is_mkw() || strcmp(hos_main_build_id, GAME_QUERIES_BUILD)) return 0;
    unsigned f = 0;
    for (int q = 0; q < GAME_QUERY_COUNT; q++)
        if (game_has(query_fns[q])) f |= 1u << q;
    return f;
}

static uint64_t ptr_at(uint64_t base, uint64_t off) {
    uint64_t p = 0;
    return game_peek_at(base, off, &p, 8) && !(p & 7) ? p : 0;
}

uint64_t game_query_node_actor(uint64_t node) {
    uint64_t p = node ? ptr_at(node, GAME_QUERY_NODE_OWNER_AT) : 0;
    if (p) p = ptr_at(p, GAME_QUERY_NODE_OWNER_AT);
    return p ? ptr_at(p, GAME_QUERY_OWNER_ACTOR_AT) : 0;
}

static int by_actor(const void *a, const void *b) {
    const uint64_t x = ((const AnswerEntry *)a)->actor, y = ((const AnswerEntry *)b)->actor;
    return x < y ? -1 : x > y;
}

int game_queries_set(int query, const GameQueryAnswer *a, int n) {
    if (query < 0 || query >= GAME_QUERY_COUNT || !(game_queries_features() >> query & 1u)) return 0;
    if (n < 0 || !a) n = 0;
    if (n > GAME_QUERY_ANSWERS_MAX) n = GAME_QUERY_ANSWERS_MAX;
    static AnswerEntry made[GAME_QUERY_ANSWERS_MAX];
    int m = 0;
    for (int i = 0; i < n; i++) {
        uint64_t vtable = 0;
        if (!a[i].actor || (a[i].actor & 7) || !game_peek(a[i].actor, &vtable, 8) || vtable != GAME_ACTOR_VTABLE) continue;
        const uint64_t comps = ptr_at(a[i].actor, GAME_ACTOR_COMPONENTS_AT);
        if (!comps) continue;
        int dup = 0;   /* (an actor answered twice: the first answer stands) */
        for (int k = 0; k < m && !dup; k++) dup = made[k].actor == a[i].actor;
        if (!dup) made[m++] = (AnswerEntry){a[i].actor, comps, a[i].value ? 1u : 0u, 0};
    }
    qsort(made, (size_t)m, sizeof made[0], by_actor);
    if (m == nlast[query] && !memcmp(made, last[query], sizeof made[0] * (size_t)m) && (m > 0) == published[query])
        return m;   /* (as published: nothing to do) */
    if (!m) {
        if (published[query] && !hos_table_publish(table_names[query], NULL)) return 0;
        published[query] = 0, nlast[query] = 0;
        return 0;
    }
    AnswerTable *t = (AnswerTable *)malloc(sizeof *t + sizeof(AnswerEntry) * (size_t)m);
    if (!t) return 0;   /* (out of memory: the table before stays, tried again next frame) */
    t->n = (uint32_t)m, t->query = (uint32_t)query;
    memcpy(t->e, made, sizeof made[0] * (size_t)m);
    if (!hos_table_publish(table_names[query], t)) {
        free(t);
        return 0;
    }
    memcpy(last[query], made, sizeof made[0] * (size_t)m);
    nlast[query] = m, published[query] = 1;
    return m;
}

void game_queries_counts(int query, GameQueryCounts *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (query < 0 || query >= GAME_QUERY_COUNT) return;
    GameQueryCounts *k = &site_counts[query];
    out->reached = __atomic_load_n(&k->reached, __ATOMIC_RELAXED);
    out->no_actor = __atomic_load_n(&k->no_actor, __ATOMIC_RELAXED);
    out->found = __atomic_load_n(&k->found, __ATOMIC_RELAXED);
    out->changed = __atomic_load_n(&k->changed, __ATOMIC_RELAXED);
}

uint32_t hos_query_answer(Ctx *c, const void *table, uint64_t node, uint32_t answer) {
    (void)c;
    const AnswerTable *t = (const AnswerTable *)table;
    if (!t || !t->n) return answer;
    GameQueryCounts *k = t->query < GAME_QUERY_COUNT ? &site_counts[t->query] : NULL;
    if (k) __atomic_add_fetch(&k->reached, 1, __ATOMIC_RELAXED);
    const uint64_t actor = game_query_node_actor(node);
    if (!actor) {
        if (k) __atomic_add_fetch(&k->no_actor, 1, __ATOMIC_RELAXED);
        return answer;
    }
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (t->e[mid].actor < actor) lo = mid + 1;
        else hi = mid;
    }
    /* (still the actor it was answered for: its components where they were) */
    if (lo >= t->n || t->e[lo].actor != actor || ptr_at(actor, GAME_ACTOR_COMPONENTS_AT) != t->e[lo].components)
        return answer;
    if (k) {
        __atomic_add_fetch(&k->found, 1, __ATOMIC_RELAXED);
        if (t->e[lo].value != answer) __atomic_add_fetch(&k->changed, 1, __ATOMIC_RELAXED);
    }
    return t->e[lo].value;
}
