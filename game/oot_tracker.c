/* (longshot) The Progress tab's live read of the game's flags (game.h game_track_read): what the tab's catalogue asks of
   the game being played (gpu/vk/progress_track.h), read through game/flags.h, the one reader of GameDataMgr, on the menu's
   thread: every read bounded, no guest context, no call into the game, nothing written. A save is loaded while the pouch
   manager is there ([0x84e98e28], as oot_pouch_count and the Debug tools' inventory take it): the game makes it with a
   save's data, and GameDataMgr alone is there from the title on. The tab reads only while it is shown, a batch at most
   every 250 ms: nothing here runs while the menu is closed. */
#include "game.h"
#include "game_host.h"
#include "flags.h"

#include <stdio.h>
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

/* The area Link is in, as the catalogue names areas: the map's name to its first '_' ("KakarikoVillage_Child"), but on
   Hyrule Field's map, which holds Lake Hylia and Lon Lon Ranch too, the area CaptionData.LocationName names when it is one
   of them: the game writes that field when it saves (a save at the lake says LakeHylia; on the map it stays until the next
   save, so a walk from the lake to the field shows the lake until then). 0 before a map is known */
int game_track_area(char *out, size_t cap) {
    char map[80], place[80];
    if (!cap || !game_current_map(map, sizeof map)) return 0;
    map[strcspn(map, "_")] = 0;
    const uint64_t mgr = game_flags_mgr();
    static const char name[] = "CaptionData.LocationName";
    if (!strcmp(map, "HyruleField") && game_flag_text(mgr, game_flag_hash(name, sizeof name - 1), place, sizeof place) &&
        (!strcmp(place, "LakeHylia") || !strcmp(place, "LonLonRanch")))
        snprintf(out, cap, "%s", place);
    else
        snprintf(out, cap, "%s", map);
    return 1;
}

int game_track_read(const GameTrackFlag *flags, int n, int32_t *values, int *at) {
    const uint8_t *slot = (const uint8_t *)hos_guest_range(TRACK_POUCH_SLOT, 8);
    uint64_t pouch = 0;
    if (slot) memcpy(&pouch, slot, 8);
    const uint64_t mgr = game_flags_mgr();
    if (n < 0 || (n && (!flags || !values || !at)) || !pouch || !mgr) return -1;
    return game_track_read_from(mgr, flags, n, values, at);
}
