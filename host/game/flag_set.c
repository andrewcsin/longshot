/* The game's own Bool setter, called from host code (flags.h game_flag_set_bool_queued): the one write of a switch that
   reaches the save, as host/hos_main.c's teleport already found for the minimap flag ("Writing only the live byte restores
   the HUD until the next load, but saves keep the old hidden value"). The setter takes (GameDataMgr, value, hash), queues
   the change for the live value and the save's copy, and the game applies the queue at its next update.

   Apart from flags.c, which tests/test_game_flags.py compiles alone with a hos.h of its own: this file calls into the game
   (game_call), which that check has no stub for. */
#include "flags.h"
#include "game.h"

int game_flag_set_bool_queued(uint64_t mgr, uint32_t hash, int value) {
    if (!mgr || !hash || !game_has(GAME_FLAG_SETTER_BOOL)) return 0;
    return game_call(NULL, GAME_FLAG_SETTER_BOOL, 0, 3, (const uint64_t[]){mgr, value ? 1u : 0u, hash}, NULL);
}
