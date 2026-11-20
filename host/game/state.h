/* The game's state as a whole (host/game/state.c): what the game is doing, the map, Link's age, whether a map loads or
   an event plays. The control bridge's samples (host/oot_state_tap.c) and the script runtime's game.state() read here.
   (hos_main.c's Debug tools, map line and Discord status still read the same flags through flags.h on Link's update.)

   Made for the acquire phase (host/game/phases.h GAME_PHASE_ACQUIRE: the main thread, between its frames) and cheap
   enough for every frame there: a few bounded guest reads (the flags service's, host/game/flags.h, and EventMgr's slot)
   and no lock, no allocation, no call into the game. Every read is bounded, never a fault, so any thread may call it.

   What may be mid-update (spike S1, wiki Modding-API-Plan): the game's background threads (actor create/delete, loading,
   placement) run through the acquire phase, and that the job workers have joined there is not proven. A map change
   writes Sequence_CurrentBanc, Sequence_IsLoadingBanc and EventMgr from those threads, so one snapshot can hold the old
   map's name with the new load's flag, or the reverse, for a frame: each field is as the game left it at its read, never
   torn within a field (a String64's text is copied whole and ended; a Bool is one byte; EventMgr's pointer is 8 bytes).
   A field that cannot be read (outside the guest window, a flag the build does not have, a table being resized) is
   absent from `have`, never a guess. */
#ifndef LONGSHOT_GAME_STATE_H
#define LONGSHOT_GAME_STATE_H
#include <stddef.h>
#include <stdint.h>

/* the flags and the slot read (all known to the host before this service: hos_main.c, oot_state_tap.c) */
#define GAME_FLAG_CURRENT_BANC 0x1d6189dau     /* Sequence_CurrentBanc (String64): the map */
#define GAME_FLAG_LOADING_BANC 0xef2b60c2u     /* Sequence_IsLoadingBanc (Bool) */
#define GAME_FLAG_CHILDHOOD 0xcea220d3u        /* Sequence_IsChildhood (Bool) */
#define GAME_EVENTMGR_SLOT 0x84c9e090ULL       /* EventMgr's holder (as SeqOneShotRequestEvent loads it); +104 the event playing */
/* the world's clock, as the AI query QueryWorldGetCurrentTime (f_82b22d10) reads it: the world manager (the pointer at
   holder at GAME_WORLD_SLOT points at: the one hos_main.c oot_set_time's ExecuteWmSetTime call is given), its clock at
   +0x578, whose vtable
   +0x30 answers the seconds since midnight. Read here as that method (GAME_WORLD_CLOCK_TIME) reads them, only while the
   clock's class has that method: its record at +0xd48, and the s32 at +8 of the record plus 0x20 (0x50 when the
   record's byte +9 has bit 1). docs/dev/reference/game-events.md#the-time-of-day */
#define GAME_WORLD_SLOT 0x84c9e898ULL
#define GAME_WORLD_CLOCK_AT 0x578
#define GAME_WORLD_CLOCK_TIME 0x802c8de0ULL    /* the clock's vtable +0x30, every class the build has with the default +0x38 */
#define GAME_WORLD_CLOCK_SLOT 0x30
#define GAME_WORLD_TIME_AT 0xd48

/* (times, in ns of hos_now_ns, the host's rules before this service) */
#define GAME_PLAYER_PRESENT_NS 250000000LL     /* Link updated within it: he is in play (hos_main.c hos_oot_player_seen) */
#define GAME_IN_MAP_NS 90000000000LL           /* within it, a map is still loaded (host/discord_activity.h DISCORD_IN_MAP_NS) */

typedef enum { GAME_MODE_TITLE, GAME_MODE_LOADING, GAME_MODE_PLAY, GAME_MODE_PAUSED, GAME_MODE_MOVIE } GameMode;

/* the fields, as bits of GameState.have and of game_state_features() */
enum {
    GAME_STATE_MODE = 1u << 0,
    GAME_STATE_MAP = 1u << 1,
    GAME_STATE_AGE = 1u << 2,
    GAME_STATE_TIME_OF_DAY = 1u << 3,   /* the world's clock, as QueryWorldGetCurrentTime reads it (GAME_WORLD_*) */
    GAME_STATE_LOADING = 1u << 4,
    GAME_STATE_PAUSED = 1u << 5,
    GAME_STATE_EVENT = 1u << 6,
    GAME_STATE_MOVIE = 1u << 7,
};

typedef struct {
    unsigned have;   /* GAME_STATE_* read this time; a field not in it is 0 */
    GameMode mode;
    char map[64];    /* the game's own name of the map (Sequence_CurrentBanc), "" when none */
    int child;       /* Link's age: 1 the child, 0 the adult */
    double hours;    /* the time of day, 0 up to 24 (GAME_STATE_TIME_OF_DAY: the world's clock, whole seconds) */
    int loading;     /* a map is loading */
    int paused;      /* the mode is GAME_MODE_PAUSED */
    int event;       /* an event (a cutscene, a map change's) is playing */
    int movie;       /* a movie player updated in the last quarter second (host/nn_vi.c hos_movie_playing) */
} GameState;

/* The fields this build can provide (GAME_STATE_*): 0 on a game that is not OoT. */
unsigned game_state_features(void);

/* The state now into *s. 1 when the game's flags exist (the mode is then read); 0 before (the first frames: s->mode is
   GAME_MODE_TITLE, s->have 0).

   The mode, as the host can tell it (in this order):
     title    no GameDataMgr, no map name, Link never updated, or not updated for GAME_IN_MAP_NS
     loading  Sequence_IsLoadingBanc
     movie    an event plays (EventMgr +104), or Link is not updated while a movie player is
     play     Link updated within GAME_PLAYER_PRESENT_NS
     paused   Link not updated for longer, within GAME_IN_MAP_NS, nothing loading or playing
   paused is inferred (the pause menu stops Link's update; no other sign of the pause menu is read): any other stop of
   Link's update reads paused too, and back at the title it reads paused until GAME_IN_MAP_NS has passed.
   On the title the map and the age are left out (the flags keep the last save's). */
int game_state_read(GameState *s);

/* One field each, for host code that needs it alone (the bridge's samples). mgr: game_flags_mgr(). 0 when not read. */
int game_state_map(uint64_t mgr, char *buf, size_t size);   /* "" in buf when not read */
int game_state_loading(uint64_t mgr, int *loading);
int game_state_child(uint64_t mgr, int *child);
int game_state_event(int *playing);
int game_state_hours(double *hours);   /* the world's clock: 0 up to 24 */

#endif
