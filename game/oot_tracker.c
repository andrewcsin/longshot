/* (longshot) The Progress tab's live read of the game's flags (game.h game_track_read): what the tab's catalogue asks of
   the game being played (gpu/vk/progress_track.h), read through game/flags.h, the one reader of GameDataMgr, on the menu's
   thread: every read bounded, no guest context, no call into the game, nothing written. A save is loaded while the pouch
   manager is there ([0x84e98e28], as oot_pouch_count and the Debug tools' inventory take it): the game makes it with a
   save's data, and GameDataMgr alone is there from the title on. The tab reads only while it is shown, a batch at most
   every 250 ms: nothing here runs while the menu is closed. */
#include "game.h"
#include "game_host.h"
#include "flags.h"

#include <string.h>

#define TRACK_POUCH_SLOT 0x84e98e28ULL   /* the pouch manager's holder, dereferenced once */

/* The flags of mgr (oot_tracker_read's, apart from whether a save is loaded: tests/oot_tracker_test.c) */
int game_track_read_from(uint64_t mgr, const GameTrackFlag *flags, int n, int32_t *values, int *at) {
    GameFlagTable bools;
    if (!game_flag_table(mgr, GAME_FLAG_BOOL, &bools) || !bools.count) return -2;
    for (int i = 0; i < n; i++) {
        const GameTrackFlag *f = &flags[i];
        int64_t v;
        int b;
        values[i] = GAME_TRACK_NONE;
        if (f->type == GAME_TRACK_KEY64) {
            const int r = game_flag_bool64(mgr, f->key, &at[i]);
            if (r >= 0) values[i] = r;
        } else if (f->key > UINT32_MAX) {
            continue;
        } else if (f->type == GAME_TRACK_BOOL) {
            if (game_flag_bool(mgr, (uint32_t)f->key, &b)) values[i] = b & 1;
        } else if (f->type == GAME_TRACK_INT || f->type == GAME_TRACK_ENUM) {
            if (game_flag_number(mgr, f->type == GAME_TRACK_INT ? GAME_FLAG_INT : GAME_FLAG_ENUM, (uint32_t)f->key, &v))
                values[i] = (int32_t)(uint32_t)v;
        }
    }
    return n;
}

int game_track_read(const GameTrackFlag *flags, int n, int32_t *values, int *at) {
    const uint8_t *slot = (const uint8_t *)hos_guest_range(TRACK_POUCH_SLOT, 8);
    uint64_t pouch = 0;
    if (slot) memcpy(&pouch, slot, 8);
    const uint64_t mgr = game_flags_mgr();
    if (n < 0 || (n && (!flags || !values || !at)) || !pouch || !mgr) return -1;
    return game_track_read_from(mgr, flags, n, values, at);
}
