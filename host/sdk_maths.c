/* The lift resolves each SDK export by name and supplies its guest entry for check mode. */
#include "hos.h"
#include "../game/game.h"

ENTRY_HOOK_SYM_AT(expf, game_libm_active) { return game_libm_call(c, entry, GAME_LIBM_EXPF); }
