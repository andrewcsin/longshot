/* Link (player.h): whether he is in play, his position, facing, life and rupees.

   The control bridge's samples (host/oot_state_tap.c) read his
   position, facing, life and rupees here; before, it held its own copies of the flags' hashes, the position's offset and
   the facing's conversion. When Link's update last ran was hos_main.c's (flight_player_seen, for the Discord status and
   the Skip title row): it is kept here now, with his actor, and hos_oot_player_seen_ns reads it.
   tests/test_game_state.py checks the reads over made-up guest memory (tests/game_state_test.c). */
#include "../hos.h"
#include "flags.h"
#include "player.h"
#include "state.h"
#include <math.h>
#include <string.h>

static uint64_t player_actor;   /* (the last update's; both written by it, read by anyone: relaxed, each whole) */
static int64_t player_seen;

unsigned game_player_features(void) {
    if (hos_game_is_mkw()) return 0;
    return GAME_PLAYER_PRESENT | GAME_PLAYER_POS | GAME_PLAYER_LIFE | GAME_PLAYER_MAX_LIFE | GAME_PLAYER_RUPEES |
        GAME_PLAYER_FACING;
}

void game_player_seen(uint64_t actor) {
    __atomic_store_n(&player_actor, actor, __ATOMIC_RELAXED);
    __atomic_store_n(&player_seen, hos_now_ns(), __ATOMIC_RELEASE);
}

int64_t game_player_seen_ns(void) { return __atomic_load_n(&player_seen, __ATOMIC_ACQUIRE); }

int game_player_pos(uint64_t actor, float pos[3]) {
    float p[3];
    if (!actor || !game_peek(actor + GAME_PLAYER_POS_AT, p, sizeof p)) return 0;
    for (int i = 0; i < 3; i++)
        if (!isfinite(p[i]) || fabsf(p[i]) > 1e6f) return 0;
    memcpy(pos, p, sizeof p);
    return 1;
}

int game_player_facing(uint64_t mgr, double *degrees) {
    float rot;
    if (!game_flag_float(mgr, GAME_FLAG_PLAYER_ROT, &rot)) return 0;
    /* (the map's rotation points the other way: + 180, in [-180, 180), 0 toward +z and 90 toward +x) */
    double d = fmod((double)rot + 360.0, 360.0);
    *degrees = (d < 0 ? d + 360.0 : d) - 180.0;
    return 1;
}

int game_player_number(uint64_t mgr, uint32_t flag, int64_t *v) { return game_flag_number(mgr, GAME_FLAG_INT, flag, v); }

/* the last updated actor while it still is Link: his vtable, and his movement pointing back at him */
static uint64_t player_now(void) {
    const int64_t seen = game_player_seen_ns();
    const uint64_t actor = __atomic_load_n(&player_actor, __ATOMIC_RELAXED);
    uint64_t vtable = 0, components = 0, movement = 0, back = 0;
    if (!seen || hos_now_ns() - seen >= GAME_PLAYER_PRESENT_NS) return 0;
    if (!game_peek(actor, &vtable, 8) || vtable != GAME_PLAYER_VTABLE ||
        !game_peek(actor + GAME_PLAYER_COMPONENTS_AT, &components, 8) || !game_peek(components + 800, &movement, 8) ||
        !game_peek(movement + 24, &back, 8) || back != actor)
        return 0;
    return actor;
}

int game_player_read(GamePlayer *p) {
    memset(p, 0, sizeof *p);
    if (!game_player_features()) return 0;
    const uint64_t actor = player_now();
    p->present = actor != 0;
    p->have |= GAME_PLAYER_PRESENT;
    if (actor && game_player_pos(actor, p->pos)) p->have |= GAME_PLAYER_POS;
    const uint64_t mgr = game_flags_mgr();
    if (game_player_facing(mgr, &p->facing)) p->have |= GAME_PLAYER_FACING;
    if (game_player_number(mgr, GAME_FLAG_LIFE, &p->life)) p->have |= GAME_PLAYER_LIFE;
    if (game_player_number(mgr, GAME_FLAG_MAX_LIFE, &p->max_life)) p->have |= GAME_PLAYER_MAX_LIFE;
    if (game_player_number(mgr, GAME_FLAG_RUPEES, &p->rupees)) p->have |= GAME_PLAYER_RUPEES;
    return p->present;
}
