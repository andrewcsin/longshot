/* The mods' skipped events (skips.h): the table rules.skips publishes and the opening sites' part of it. */
#include "../hos.h"
#include "flags.h"
#include "sites.h"
#include "skips.h"
#include <stdlib.h>
#include <string.h>

const void *volatile hos_event_skips_table;   /* (host/game/sites.def's HOS_TABLE line): NULL while no mod skips */

typedef struct {
    uint32_t n, pad;
    char name[][GAME_SKIP_NAME];
} SkipTable;

static volatile uint32_t done;
static volatile int armed;               /* the latest event asked for is one a mod skips */
static char armed_name[GAME_SKIP_NAME];  /* (its name, for the log) */

unsigned game_skips_done(void) { return __atomic_load_n(&done, __ATOMIC_RELAXED); }

int game_skips_set(const char (*names)[GAME_SKIP_NAME], int n) {
    if (n <= 0 || !names) {
        __atomic_store_n(&armed, 0, __ATOMIC_RELAXED);
        return hos_table_publish("events.skips", NULL);
    }
    if (n > GAME_SKIPS_MAX) n = GAME_SKIPS_MAX;
    SkipTable *t = (SkipTable *)malloc(sizeof *t + (size_t)n * GAME_SKIP_NAME);
    if (!t) return 0;
    t->n = (uint32_t)n, t->pad = 0;
    for (int i = 0; i < n; i++) memcpy(t->name[i], names[i], GAME_SKIP_NAME), t->name[i][GAME_SKIP_NAME - 1] = 0;
    if (hos_table_publish("events.skips", t)) return 1;
    free(t);
    return 0;
}

/* the guest's NUL-ended text at p into out (cut at cap), bounded reads; "" when there is none */
static void read_name(uint64_t p, char *out, size_t cap) {
    size_t i = 0;
    out[0] = 0;
    for (; p && i + 1 < cap; i++) {
        char ch;
        if (!game_peek(p + i, &ch, 1) || !ch) break;
        out[i] = ch;
    }
    out[i] = 0;
}

int game_skips_site(Ctx *c, int mode) {
    if (mode == 3) {   /* (each of Link's updates out of an event: one load while no mod skips) */
        if (!__atomic_load_n(&hos_event_skips_table, __ATOMIC_RELAXED)) return -1;
        if (__atomic_load_n(&armed, __ATOMIC_RELAXED)) __atomic_store_n(&armed, 0, __ATOMIC_RELAXED);
        return 0;
    }
    const SkipTable *t = (const SkipTable *)hos_table_enter(&hos_table_readers_events_skips, &hos_event_skips_table);
    int r = -1;
    if (t && c) {
        r = 0;
        if (mode == 0) {
            uint64_t arg = c->x[1], p = 0;
            char name[GAME_SKIP_NAME];
            if (arg) game_peek(arg + GAME_SKIP_REQUEST_NAME_AT, &p, 8);
            read_name(p, name, sizeof name);
            if (name[0]) {
                int hit = 0;
                for (uint32_t i = 0; i < t->n && !hit; i++) hit = !strcmp(t->name[i], name);
                if (hit && !__atomic_load_n(&armed, __ATOMIC_RELAXED)) hos_log("skips: %s asked for: a mod skips it", name);
                if (hit) memcpy(armed_name, name, sizeof name);
                __atomic_store_n(&armed, hit, __ATOMIC_RELAXED);
            }
        } else if (__atomic_load_n(&armed, __ATOMIC_RELAXED)) {
            if (mode == 2) {
                c->x[0] = 1;   /* (the latest event: skipped) */
                r = 1;
            } else if (mode == 1) {
                const uint64_t player = c->x[0];
                uint8_t *hold = player ? (uint8_t *)game_guest_at(player, GAME_SKIP_PLAYER_HOLD_AT, 1) : NULL;
                if (hold) {
                    *hold &= (uint8_t)~1u;
                    HOS_WRITTEN(hold, 1);
                }
                __atomic_add_fetch(&done, 1, __ATOMIC_RELAXED);
                r = 1;
            }
        }
    }
    hos_table_leave(&hos_table_readers_events_skips);
    return r;
}
