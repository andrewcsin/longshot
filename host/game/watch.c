/* The game's moments for the script runtime (watch.h): map loads, save requests, watched flags. What the game gives and
   how sure each is: docs/dev/reference/game-events.md. Polled at the acquire phase on the main thread, except the save
   request's count, which the game's thread adds to (an atomic). */
#include "flags.h"
#include "state.h"
#include "watch.h"
#include <string.h>

/* ---- map loads ----

   was_loading and last_map are the last poll's: the load flag, and the map while nothing loaded ("" before any). A load
   starting tells loading with the map left (none when the game is on the title screen: state.h's mode); its end tells
   loaded with the map read then (Sequence_CurrentBanc as the load left it, whatever the mode reads: Link may not have
   updated yet). A map that changed while nothing loaded is a load the polls did not see: both, in one poll. */
static int maps_on, maps_seen, was_loading;
static char last_map[GAME_WATCH_MAP], load_from[GAME_WATCH_MAP];

void game_watch_maps(int on) {
    maps_on = on != 0;
    maps_seen = 0;   /* (on again: a baseline first, so nothing that happened while off is told) */
}

int game_watch_maps_on(void) { return maps_on; }

static void copy_map(char *dst, const char *src) {
    size_t n = 0;
    while (n < GAME_WATCH_MAP - 1 && src[n]) n++;
    memcpy(dst, src, n);
    dst[n] = 0;
}

void game_watch_maps_poll(const GameMapSink *sink, void *user) {
    if (!maps_on) return;
    const uint64_t mgr = game_flags_mgr();
    int loading = 0;
    char map[GAME_WATCH_MAP] = "";
    if (!mgr || !game_state_loading(mgr, &loading)) return;   /* (the game's flags not made: nothing known yet) */
    if (!game_state_map(mgr, map, sizeof map)) map[0] = 0;
    if (!maps_seen) {   /* (the baseline: a load under way is told at its end, from "") */
        maps_seen = 1, was_loading = loading;
        copy_map(last_map, loading ? "" : map);
        load_from[0] = 0;
        return;
    }
    if (loading && !was_loading) {
        GameState s;
        const int title = game_state_read(&s) && (s.have & GAME_STATE_MODE) && s.mode == GAME_MODE_TITLE;
        copy_map(load_from, title ? "" : last_map);
        was_loading = 1;
        if (sink && sink->loading) sink->loading(user, load_from);
        return;
    }
    if (!loading && was_loading) {
        was_loading = 0;
        if (!map[0]) {   /* (no map after the load: the title screen's; nothing to tell, nothing to leave next time) */
            last_map[0] = 0;
            return;
        }
        copy_map(last_map, map);
        if (sink && sink->loaded) sink->loaded(user, map, load_from);
        return;
    }
    if (!loading && map[0] && strcmp(map, last_map)) {   /* (a change no poll saw loading) */
        copy_map(load_from, last_map);
        copy_map(last_map, map);
        if (sink && sink->loading) sink->loading(user, load_from);
        if (sink && sink->loaded) sink->loaded(user, map, load_from);
    }
}

/* ---- save requests ---- */

static int saves_on, saves;

void game_watch_saves(int on) {
    __atomic_store_n(&saves_on, on != 0, __ATOMIC_RELAXED);
    if (!on) __atomic_store_n(&saves, 0, __ATOMIC_RELAXED);
}

int game_watch_saves_on(void) { return __atomic_load_n(&saves_on, __ATOMIC_RELAXED); }

void game_watch_note_save(void) {
    if (__atomic_load_n(&saves_on, __ATOMIC_RELAXED)) __atomic_add_fetch(&saves, 1, __ATOMIC_RELAXED);
}

int game_watch_saves_take(void) { return __atomic_exchange_n(&saves, 0, __ATOMIC_RELAXED); }

/* ---- flags ---- */

static uint32_t watched[GAME_WATCH_FLAGS_MAX];
static int64_t last[GAME_WATCH_FLAGS_MAX];
static unsigned char known[GAME_WATCH_FLAGS_MAX];   /* last[] holds a read */
static int nwatched;

int game_watch_flag_value(uint32_t hash, int64_t *v) {
    const uint64_t mgr = game_flags_mgr();
    if (!mgr) return -1;
    int b;
    if (game_flag_bool(mgr, hash, &b)) return *v = b, 1;
    static const int kinds[] = {GAME_FLAG_INT, GAME_FLAG_ENUM, GAME_FLAG_UINT};   /* (game.flags.get's, in its order) */
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        if (game_flag_number(mgr, kinds[k], hash, v)) return 1;
    return 0;
}

void game_watch_flags_set(const uint32_t *hashes, int n) {
    if (n < 0) n = 0;
    if (n > GAME_WATCH_FLAGS_MAX) n = GAME_WATCH_FLAGS_MAX;
    uint32_t h[GAME_WATCH_FLAGS_MAX];
    int64_t v[GAME_WATCH_FLAGS_MAX];
    unsigned char k[GAME_WATCH_FLAGS_MAX];
    for (int i = 0; i < n; i++) {   /* (one kept from before keeps its last read) */
        h[i] = hashes[i], k[i] = 0, v[i] = 0;
        for (int j = 0; j < nwatched; j++)
            if (watched[j] == hashes[i]) {
                k[i] = known[j], v[i] = last[j];
                break;
            }
    }
    memcpy(watched, h, sizeof *h * (size_t)n);
    memcpy(last, v, sizeof *v * (size_t)n);
    memcpy(known, k, (size_t)n);
    nwatched = n;
}

int game_watch_flags_count(void) { return nwatched; }

void game_watch_flags_poll(void (*changed)(void *user, uint32_t hash, int64_t value, int64_t previous), void *user) {
    for (int i = 0; i < nwatched; i++) {
        int64_t v;
        if (game_watch_flag_value(watched[i], &v) <= 0) continue;   /* (unreadable now: kept as it was) */
        if (known[i] && v != last[i] && changed) changed(user, watched[i], v, last[i]);
        known[i] = 1, last[i] = v;
    }
}
