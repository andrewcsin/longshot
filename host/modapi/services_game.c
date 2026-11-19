/* The services of API 0.1 that read the game: game.state, game.flags.* and player.* (host/modapi/longshot_api.h's
   lsapi_impl_*), each through a game service of milestone M3 (the Modding API Plan): reading the game's memory belongs to
   host/game/, where no other host file is to hold a guest address for game state, not to the script runtime.

   game.flags reads M3's flags service (host/game/flags.h, the one reader of GameDataMgr): a flag is named by the game's
   own name ("PlayerStatus.Life"), hashed as the game hashes it, and is a flag when a Bool (0 or 1), Int, Enum or UInt
   container holds it. (Longshot's own name list, which the API's docs promise, does not exist yet: any name the game
   has is a flag here, and Float and String64 flags are not ones game.flags reads.) Every read is bounded, so the acquire
   phase may read it; the values are as the game left them.

   The others wait for services that do not exist yet. Until they land, their features are absent here: longshot.has()
   says false, a call throws NotAvailable naming the feature (the generated thunk checks the feature before it calls
   these), and a mod that "requires" one stays off with the reason "feature".

   What each waits for:
     game.state, game.timeOfDay   a game-state service: the mode (title, loading, play, paused, movie), the map's name from
                                  the name list, Link's age and the time of day, read where they are consistent at the
                                  acquire phase. (host/oot_state_tap.c reads some of these on Link's update for the control
                                  bridge, not at the phase; M3 piece 3 moves it onto the services.)
     player.*                     the player service (M3 piece 4): Link's position, velocity, life, rupees and wallet.

   When one lands, its features turn on in modrt_game_has and its function calls it; the tests (tests/modrt_test.c) already
   put a scripted game in this file's place, so the runtime's side is done. */
#include "modrt_internal.h"

#include <string.h>

#include "game/flags.h"

bool modrt_game_has(lsapi_feature f) {
    return f == LSAPI_FEATURE_GAME_FLAGS || f == LSAPI_FEATURE_GAME_FLAGS_GET || f == LSAPI_FEATURE_GAME_FLAGS_EXISTS;
}

lsapi_status lsapi_impl_game_state(lsapi_ctx *ctx, lsapi_game_state *out) {
    memset(out, 0, sizeof *out);
    modrt_message(ctx, "the game's state has no service yet (M3)");
    return LSAPI_E_NOT_AVAILABLE;
}

/* A number flag of that name: 1 with its value, 0 none, -1 the game's flags are not made yet (the first frames) */
static int flag_value(lsapi_str name, int64_t *v) {
    const uint64_t mgr = game_flags_mgr();
    if (!mgr) return -1;
    const uint32_t hash = game_flag_hash(name.ptr, name.len);
    int b;
    if (game_flag_bool(mgr, hash, &b)) {
        *v = b;
        return 1;
    }
    static const int kinds[] = {GAME_FLAG_INT, GAME_FLAG_ENUM, GAME_FLAG_UINT};
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        if (game_flag_number(mgr, kinds[k], hash, v)) return 1;
    return 0;
}

lsapi_status lsapi_impl_game_flags_get(lsapi_ctx *ctx, lsapi_str name, int64_t *out) {
    *out = 0;
    const int r = flag_value(name, out);
    if (r > 0) return LSAPI_OK;
    if (r < 0) modrt_message(ctx, "the game's flags are not made yet (game.flags.exists says false until they are)");
    else modrt_message(ctx, "no flag named \"%.*s\" in this game build", (int)(name.len > 80 ? 80 : name.len), name.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}

lsapi_status lsapi_impl_game_flags_exists(lsapi_ctx *ctx, lsapi_str name, bool *out) {
    (void)ctx;
    int64_t v;
    *out = flag_value(name, &v) > 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_player_state(lsapi_ctx *ctx, lsapi_player *out) {
    memset(out, 0, sizeof *out);
    modrt_message(ctx, "Link has no service yet (M3)");
    return LSAPI_E_NOT_AVAILABLE;
}
