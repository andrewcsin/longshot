/* The game's state as a whole (state.h): the mode, the map, Link's age, a load, an event, a movie.

   The control bridge's samples (host/oot_state_tap.c) read the map,
   the load, the age and the event here; before, it held its own copies of the flags' hashes and EventMgr's slot, and its
   own bounded reader (now game_peek, host/game/flags.c). The mode's rules are the host's own from before: Link's update
   seen within a quarter second is play (hos_main.c hos_oot_player_seen), within 90 s a map is still loaded (the Discord
   status's DISCORD_IN_MAP_NS), a movie player updated within a quarter second plays a movie (host/nn_vi.c, the movie
   pacing). tests/test_game_state.py checks them over made-up guest memory (tests/game_state_test.c). */
#include "../hos.h"
#include "flags.h"
#include "player.h"
#include "state.h"
#include <string.h>

int hos_movie_playing(void);   /* (host/nn_vi.c) */

unsigned game_state_features(void) {
    if (hos_game_is_mkw()) return 0;
    return GAME_STATE_MODE | GAME_STATE_MAP | GAME_STATE_AGE | GAME_STATE_LOADING | GAME_STATE_PAUSED | GAME_STATE_EVENT |
        GAME_STATE_MOVIE | GAME_STATE_TIME_OF_DAY;
}

int game_state_hours(double *hours) {
    uint64_t holder = 0, world = 0, clock = 0, vtable = 0, method = 0, record = 0;
    uint8_t flags = 0;
    int32_t seconds = 0;
    if (!game_peek(GAME_WORLD_SLOT, &holder, 8) || !game_peek(holder, &world, 8) || !world || (world & 7) ||
        !game_peek_at(world, GAME_WORLD_CLOCK_AT, &clock, 8) || !clock || (clock & 7) || !game_peek(clock, &vtable, 8) ||
        !game_peek_at(vtable, GAME_WORLD_CLOCK_SLOT, &method, 8) || method != GAME_WORLD_CLOCK_TIME ||
        !game_peek_at(clock, GAME_WORLD_TIME_AT, &record, 8) || !record || (record & 7) ||
        !game_peek_at(record, 9, &flags, 1) || !game_peek_at(record, 8 + ((flags & 2) ? 0x50 : 0x20), &seconds, 4))
        return 0;
    /* (seconds since midnight; the query takes them modulo a day, as here) */
    const int64_t day = 86400, s = ((int64_t)seconds % day + day) % day;
    *hours = (double)s / 3600.0;
    return 1;
}

int game_state_map(uint64_t mgr, char *buf, size_t size) {
    return game_flag_text(mgr, GAME_FLAG_CURRENT_BANC, buf, size);
}

int game_state_loading(uint64_t mgr, int *loading) { return game_flag_bool(mgr, GAME_FLAG_LOADING_BANC, loading); }

int game_state_child(uint64_t mgr, int *child) { return game_flag_bool(mgr, GAME_FLAG_CHILDHOOD, child); }

int game_state_event(int *playing) {
    uint64_t holder = 0, events = 0, event = 0;
    if (!game_peek(GAME_EVENTMGR_SLOT, &holder, 8) || !game_peek(holder, &events, 8) || !game_peek(events + 104, &event, 8))
        return 0;
    *playing = event != 0;
    return 1;
}

int game_state_read(GameState *s) {
    memset(s, 0, sizeof *s);
    s->mode = GAME_MODE_TITLE;
    if (!game_state_features()) return 0;
    const uint64_t mgr = game_flags_mgr();
    if (!mgr) return 0;
    s->have |= GAME_STATE_MODE;
    if (game_state_map(mgr, s->map, sizeof s->map) && s->map[0]) s->have |= GAME_STATE_MAP;
    else s->map[0] = 0;
    if (game_state_child(mgr, &s->child)) s->have |= GAME_STATE_AGE;
    if (game_state_loading(mgr, &s->loading)) s->have |= GAME_STATE_LOADING;
    if (game_state_event(&s->event)) s->have |= GAME_STATE_EVENT;
    if (game_state_hours(&s->hours)) s->have |= GAME_STATE_TIME_OF_DAY;
    s->movie = hos_movie_playing() != 0;
    s->have |= GAME_STATE_MOVIE | GAME_STATE_PAUSED;

    const int64_t seen = game_player_seen_ns(), since = seen ? hos_now_ns() - seen : INT64_MAX;
    if (!(s->have & GAME_STATE_MAP) || !seen || since >= GAME_IN_MAP_NS) s->mode = GAME_MODE_TITLE;
    else if (s->loading) s->mode = GAME_MODE_LOADING;
    else if (s->event) s->mode = GAME_MODE_MOVIE;
    else if (since < GAME_PLAYER_PRESENT_NS) s->mode = GAME_MODE_PLAY;
    else if (s->movie) s->mode = GAME_MODE_MOVIE;
    else s->mode = GAME_MODE_PAUSED;
    s->paused = s->mode == GAME_MODE_PAUSED;
    if (s->mode == GAME_MODE_TITLE) {   /* (no map and no Link there: the flags keep the last save's, which are not now's) */
        s->have &= ~(unsigned)(GAME_STATE_MAP | GAME_STATE_AGE | GAME_STATE_TIME_OF_DAY);
        s->map[0] = 0, s->child = 0, s->hours = 0;
    }
    return 1;
}
