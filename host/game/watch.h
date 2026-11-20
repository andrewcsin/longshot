/* The game's moments the script runtime tells mods of (host/game/watch.c): a map's load and its end, the game's save
   requests, and the flags some mod named. What each comes from in the game, and how sure it is:
   docs/dev/reference/game-events.md. In short:

     - a map load is the game's own flag Sequence_IsLoadingBanc going 1 and back to 0, and the map its
       Sequence_CurrentBanc (both read by host/game/state.c for game.state()); the map left is the last one read while
       nothing loaded and the game was not on the title screen (state.h's mode). Polled at the acquire phase (main
       thread): a load that starts and ends between two polls, or a map changed with no load seen, is told as both;
     - a save request is the save manager's, at the site save.request (host/hos_main.c hos_oot_trace_save, past the
       Transition autosave's suppression): counted here from the game's thread, taken at the next poll;
     - a watched flag is read by its hash through the flags service (host/game/flags.h) once a poll and compared with the
       last read: the game's flags have many writers on many threads (its setters, its save load, its events), so no
       writer is hooked; a change and its change back between two polls are not seen.

   Nothing here runs with nothing watching (parity gate 5): no flag or state is read and the save count is one relaxed
   load at the request until game_watch_maps(1), game_watch_saves(1) or a non-empty game_watch_flags_set. Every read is
   bounded (game_peek), never a fault. tests/test_game_watch.py checks the polls over made-up guest memory
   (tests/game_watch_test.c). */
#ifndef LONGSHOT_GAME_WATCH_H
#define LONGSHOT_GAME_WATCH_H
#include <stdint.h>

#define GAME_WATCH_MAP 64          /* a map's name, its NUL included (String64) */
#define GAME_WATCH_FLAGS_MAX 256   /* flags watched at once */

/* ---- map loads ---- */

/* What a poll saw: a load began (from: the map left, "" none) or ended (map: the map now, from: as its loading said).
   A poll that sees both tells loading first */
typedef struct {
    void (*loading)(void *user, const char *from);
    void (*loaded)(void *user, const char *map, const char *from);
} GameMapSink;

/* On: the next poll reads the state as it is, telling nothing (a load under way then is told at its end, from ""). Off:
   nothing is read. Main thread */
void game_watch_maps(int on);
int game_watch_maps_on(void);
void game_watch_maps_poll(const GameMapSink *sink, void *user);

/* ---- save requests ---- */

void game_watch_saves(int on);   /* (off: requests not counted, the count dropped) */
int game_watch_saves_on(void);
/* the game asked for a save: any thread (the site's), one relaxed load while off */
void game_watch_note_save(void);
/* the requests counted since the last take (main thread) */
int game_watch_saves_take(void);

/* ---- flags ---- */

/* The flags watched from now on, by hash (game_flag_hash), n at most GAME_WATCH_FLAGS_MAX (more: the first that many).
   A hash watched before keeps its last value; a new one is read first at the next poll, which tells nothing of it. 0:
   none, nothing read. Main thread */
void game_watch_flags_set(const uint32_t *hashes, int n);
int game_watch_flags_count(void);
/* Each watched flag that changed since its last read, in the order set: changed(user, hash, value, previous). A flag
   that cannot be read now (the game's flags not made yet, or not one this build has) keeps its last value and tells
   nothing */
void game_watch_flags_poll(void (*changed)(void *user, uint32_t hash, int64_t value, int64_t previous), void *user);
/* A number flag (Bool 0 or 1, Int, Enum or UInt: what game.flags reads) of that hash: 1 with *v, 0 none, -1 the game's
   flags not made yet */
int game_watch_flag_value(uint32_t hash, int64_t *v);

#endif
