/* The services of API 0.1 that read the game: game.state, game.flags.* and player.* (host/modapi/longshot_api.h's
   lsapi_impl_*). Each waits for a game service of milestone M3 (the Modding API Plan): reading the game's memory belongs to
   host/game/, where no other host file is to hold a guest address for game state, not to the script runtime. So until
   those services land, their features are absent here: longshot.has() says false, a call throws NotAvailable naming the
   feature (the generated thunk checks the feature before it calls these), and a mod that "requires" one stays off with the
   reason "feature".

   What each waits for:
     game.state, game.timeOfDay   a game-state service: the mode (title, loading, play, paused, movie), the map's name from
                                  the name list, Link's age and the time of day, read where they are consistent at the
                                  acquire phase. (host/oot_state_tap.c reads some of these on Link's update for the control
                                  bridge, not at the phase; M3 piece 3 moves it onto the services.)
     game.flags.get, .exists      the flags service, host/game/flags.c (M3 piece 1), with Longshot's flag name list.
     player.*                     the player service (M3 piece 4): Link's position, velocity, life, rupees and wallet.

   When one lands, its features turn on in modrt_game_has and its function calls it; the tests (tests/modrt_test.c) already
   put a scripted game in this file's place, so the runtime's side is done. */
#include "modrt_internal.h"

#include <string.h>

bool modrt_game_has(lsapi_feature f) {
    (void)f;
    return false;
}

lsapi_status lsapi_impl_game_state(lsapi_ctx *ctx, lsapi_game_state *out) {
    memset(out, 0, sizeof *out);
    modrt_message(ctx, "the game's state has no service yet (M3)");
    return LSAPI_E_NOT_AVAILABLE;
}

lsapi_status lsapi_impl_game_flags_get(lsapi_ctx *ctx, lsapi_str name, int64_t *out) {
    (void)name;
    *out = 0;
    modrt_message(ctx, "the flags have no service yet (M3)");
    return LSAPI_E_NOT_AVAILABLE;
}

lsapi_status lsapi_impl_game_flags_exists(lsapi_ctx *ctx, lsapi_str name, bool *out) {
    (void)name;
    *out = false;
    modrt_message(ctx, "the flags have no service yet (M3)");
    return LSAPI_E_NOT_AVAILABLE;
}

lsapi_status lsapi_impl_player_state(lsapi_ctx *ctx, lsapi_player *out) {
    memset(out, 0, sizeof *out);
    modrt_message(ctx, "Link has no service yet (M3)");
    return LSAPI_E_NOT_AVAILABLE;
}
