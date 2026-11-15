/* (longshot) Diagnostic presentation of a PvP setup room, and with HOS_COOP_PVP_NATIVE=1 (a test switch, off by default) the
   hand-over of a checked Ready to the native receiver adapter (host/oot_coop_pvp.c). */
#ifndef COOP_DUEL_MENU_H
#define COOP_DUEL_MENU_H
#include "coop.h"
#include "coop_duel.h"
#include "coop_state.h"
#include "../gpu/vk/vk_api.h"
void hos_coop_duel_menu_view(MkwVkCoopView *out, const CoopView *view, const CoopOffer *offer);
int hos_coop_duel_menu_ready(const char *digest, uint32_t epoch);
/* The signed terms of this room as a duel (id: the rules epoch), for the adapter, with this game's participant index. 1 when the room
   can hold a duel now (PvP mode, accepted terms, a temporary copy, exactly two present players, a valid arena descriptor). 0: why (when
   not NULL) is set to the first condition that failed, in words; the text may be a shared buffer, so copy it before the next call. */
int hos_coop_duel_native_terms(CoopDuelTerms *out, unsigned *self, const char **why);
/* "ready" or "cancel", from the live input file's "!duel ..." lines. 1 when taken. */
int hos_coop_duel_live(const char *action);
#endif
