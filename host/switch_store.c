/* (longshot) The switches that change during a run: switch_store.h. The table is switches.def's rows (name, kind, type) and
   switches_live.def's names, both sorted by name (tests/test_switch_table.py, tests/test_switch_store.py). */
#include "switch_store.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void hos_log(const char *fmt, ...);

unsigned hos_sw_gen = 1;

typedef struct {
    const char *name, *type, *kind;
} Row;
static const Row rows[] = {
#define SW(name, kind, type, unset, summary) {#name, #type, #kind},
#define GONE(name, since, became)
#include "../gpu/vk/switches.def"
#undef SW
#undef GONE
};
#define N_ROWS (sizeof rows / sizeof rows[0])
static const char *const live_names[] = {
#define LIVE(name) #name,
#include "../gpu/vk/switches_live.def"
#undef LIVE
};
#define N_LIVE (sizeof live_names / sizeof live_names[0])

/* per live switch: whether the environment's text has been taken, the text the game reads now, the one set for the next apply.
   now_v is written under the lock and read without it (the pointer whole, the text it points at never changed or freed) */
static int taken[N_LIVE];
static const char *now_v[N_LIVE];
static const char *pend_v[N_LIVE];
static int pend_set[N_LIVE];
static SRWLOCK lock = SRWLOCK_INIT;

static int live_index(const char *name) {
    size_t lo = 0, hi = N_LIVE;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int c = strcmp(live_names[mid], name);
        if (!c) return (int)mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}
static const Row *row_of(const char *name) {
    size_t lo = 0, hi = N_ROWS;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int c = strcmp(rows[mid].name, name);
        if (!c) return &rows[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}
static const char *copy(const char *s) {
    if (!s) return NULL;
    const size_t n = strlen(s) + 1;
    char *c = malloc(n);
    if (c) memcpy(c, s, n);
    return c;
}
/* (the lock held) the environment's text taken once, before an apply or a set gives the switch another */
static void take_env(int i) {
    if (__atomic_load_n(&taken[i], __ATOMIC_RELAXED)) return;
    __atomic_store_n(&now_v[i], copy(getenv(live_names[i])), __ATOMIC_RELEASE);
    __atomic_store_n(&taken[i], 1, __ATOMIC_RELEASE);
}

void hos_sw_init(void) {
    AcquireSRWLockExclusive(&lock);
    for (size_t i = 0; i < N_LIVE; i++) take_env((int)i);
    ReleaseSRWLockExclusive(&lock);
}

const char *hos_sw_env(const char *name) {
    const int i = live_index(name);
    if (i < 0) return getenv(name);
    if (!__atomic_load_n(&taken[i], __ATOMIC_ACQUIRE)) {
        AcquireSRWLockExclusive(&lock);
        take_env(i);
        ReleaseSRWLockExclusive(&lock);
    }
    return __atomic_load_n(&now_v[i], __ATOMIC_ACQUIRE);
}

int hos_sw_live(const char *name) { return name && live_index(name) >= 0; }

static int says(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(why, cap, fmt, a);
        va_end(a);
    }
    return 0;
}
/* whether value is one a switch of that type takes: a number for an int (its rule: strtol, any base) or a float */
static int value_fits(const char *type, const char *value) {
    if (!value) return 1;
    char *end;
    if (!strcmp(type, "int")) {
        (void)strtol(value, &end, 0);
        return end != value && !*end;
    }
    if (!strcmp(type, "float")) {
        (void)strtod(value, &end);
        return end != value && !*end;
    }
    return 1;
}

int hos_sw_set(const char *name, const char *value, char *why, size_t cap) {
    const Row *r = name ? row_of(name) : NULL;
    if (!r) return says(why, cap, "%.80s is not a switch of this build", name ? name : "(no name)"), HOS_SW_UNKNOWN;
    const int i = live_index(name);
    if (i < 0)
        return says(why, cap, "%s is read once, as the game starts: set it in the environment or longshot_env.txt and start "
                    "again", name), HOS_SW_AT_START;
    if (!value_fits(r->type, value))
        return says(why, cap, "%s is a switch of type %s: \"%.40s\" is no number", name, r->type, value), HOS_SW_BAD_VALUE;
    const char *v = copy(value);
    AcquireSRWLockExclusive(&lock);
    take_env(i);
    pend_v[i] = v;   /* (an earlier pending text is kept: a client may still be reading it from switch_get) */
    pend_set[i] = 1;
    ReleaseSRWLockExclusive(&lock);
    return says(why, cap, "%s: %s at the next apply", name, value ? value : "unset"), HOS_SW_OK;
}

int hos_sw_pending(void) {
    int n = 0;
    AcquireSRWLockExclusive(&lock);
    for (size_t i = 0; i < N_LIVE; i++) n += pend_set[i];
    ReleaseSRWLockExclusive(&lock);
    return n;
}

static int same_text(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }

int hos_sw_apply(char *names, size_t cap) {
    char said[512];
    size_t at = 0;
    int changed = 0;
    if (names && cap) names[0] = 0;
    said[0] = 0;
    AcquireSRWLockExclusive(&lock);
    for (size_t i = 0; i < N_LIVE; i++) {
        if (!pend_set[i]) continue;
        pend_set[i] = 0;
        if (same_text(now_v[i], pend_v[i])) continue;
        __atomic_store_n(&now_v[i], pend_v[i], __ATOMIC_RELEASE);
        changed++;
        char one[160];
        const char *shown = pend_v[i] && strpbrk(pend_v[i], "/\\") ? "<a path>" : pend_v[i];   /* (a log is shared: no folders) */
        snprintf(one, sizeof one, shown ? "%s=%.60s" : "%s unset", live_names[i], shown);
        if (names && cap && at < cap) at += (size_t)snprintf(names + at, cap - at, "%s%s", at ? ", " : "", one);
        const size_t s = strlen(said);
        if (s < sizeof said) snprintf(said + s, sizeof said - s, "%s%s", s ? ", " : "", one);
    }
    /* (after the texts: a reader that sees the new generation finds them) */
    const unsigned g = changed ? __atomic_add_fetch(&hos_sw_gen, 1, __ATOMIC_RELEASE) : hos_sw_generation();
    ReleaseSRWLockExclusive(&lock);
    if (changed) hos_log("switches: applied (%u): %s", g, said);
    return changed;
}

int hos_sw_each(int i, const char **name, const char **type, const char **kind, int *live, const char **now,
                const char **pending, int *pending_set) {
    if (i < 0 || (size_t)i >= N_ROWS) return 0;
    const Row *r = &rows[i];
    const int l = live_index(r->name);
    *name = r->name, *type = r->type, *kind = r->kind, *live = l >= 0;
    *now = l >= 0 ? hos_sw_env(r->name) : getenv(r->name);
    AcquireSRWLockExclusive(&lock);
    *pending_set = l >= 0 && pend_set[l];
    *pending = *pending_set ? pend_v[l] : NULL;
    ReleaseSRWLockExclusive(&lock);
    return 1;
}
