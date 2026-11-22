/* The ocarina's songs as the game recognises them (ocarina.h has where each part comes from). */
#include "../hos.h"
#include "flags.h"
#include "ocarina.h"
#include "sites.h"
#include <stdlib.h>
#include <string.h>

extern volatile int hos_oc_buttons_used, hos_oc_mic_seen;   /* (host/nn_hid.c oc_track) */
extern volatile unsigned hos_oc_starts;                      /* (host/nn_hid.c: bumped by the site ocarina.waitStart) */

const void *volatile hos_ocarina_sung_table;   /* (host/game/sites.def's HOS_TABLE line): NULL while no flag is bound */

typedef struct {
    uint32_t n, pad;
    uint32_t hash[];
} BindTable;

static volatile uint32_t told;      /* songs told since the start */
static unsigned told_attempt;       /* (the game's thread's: the attempt whose song was told) */
static int told_any;

static int watch_on;
static volatile int ring_lock;
static GameSong ring[GAME_OCARINA_SEEN];
static int ring_n;

unsigned game_ocarina_songs(void) { return __atomic_load_n(&told, __ATOMIC_RELAXED); }

void game_ocarina_watch(int on) {
    __atomic_store_n(&watch_on, on != 0, __ATOMIC_RELAXED);
    if (!on) {
        while (__atomic_test_and_set(&ring_lock, __ATOMIC_ACQUIRE)) {}
        ring_n = 0;
        __atomic_clear(&ring_lock, __ATOMIC_RELEASE);
    }
}

int game_ocarina_watch_on(void) { return __atomic_load_n(&watch_on, __ATOMIC_RELAXED); }

int game_ocarina_take(GameSong *out, int max) {
    while (__atomic_test_and_set(&ring_lock, __ATOMIC_ACQUIRE)) {}
    const int n = ring_n < max ? ring_n : max;
    memcpy(out, ring, sizeof *out * (size_t)n);
    ring_n = 0;
    __atomic_clear(&ring_lock, __ATOMIC_RELEASE);
    return n;
}

int game_ocarina_binds(const uint32_t *hashes, int n) {
    if (n <= 0 || !hashes) return hos_table_publish("ocarina.sung", NULL);
    if (n > GAME_OCARINA_BINDS) n = GAME_OCARINA_BINDS;
    BindTable *t = (BindTable *)malloc(sizeof *t + sizeof t->hash[0] * (size_t)n);
    if (!t) return 0;
    t->n = (uint32_t)n, t->pad = 0;
    memcpy(t->hash, hashes, sizeof t->hash[0] * (size_t)n);
    if (hos_table_publish("ocarina.sung", t)) return 1;
    free(t);
    return 0;
}

void game_ocarina_melody(int melody) {
    if (melody < 0 || melody >= GAME_SONGS) return;   /* (none recognised: the flows ask before a song too) */
    const unsigned attempt = hos_oc_starts;
    if (told_any && attempt == told_attempt) return;   /* (the same song asked again by the result's switches) */
    told_any = 1, told_attempt = attempt;
    const int sung = !hos_oc_buttons_used && hos_oc_mic_seen;
    __atomic_add_fetch(&told, 1, __ATOMIC_RELAXED);

    /* the bound flags first: the flow reads them as soon as this query returns */
    const BindTable *t = (const BindTable *)hos_table_enter(&hos_table_readers_ocarina_sung, &hos_ocarina_sung_table);
    if (t) {
        const uint64_t mgr = game_flags_mgr();
        for (uint32_t i = 0; mgr && i < t->n; i++) game_flag_set_bool(mgr, t->hash[i], sung);
    }
    hos_table_leave(&hos_table_readers_ocarina_sung);

    if (__atomic_load_n(&watch_on, __ATOMIC_RELAXED)) {
        while (__atomic_test_and_set(&ring_lock, __ATOMIC_ACQUIRE)) {}
        if (ring_n < GAME_OCARINA_SEEN) ring[ring_n].song = melody, ring[ring_n].sung = sung, ring_n++;
        __atomic_clear(&ring_lock, __ATOMIC_RELEASE);
    }
    hos_log("ocarina: song %d recognised, %s", melody, sung ? "heard (the microphone)" : "played on the buttons");
}
