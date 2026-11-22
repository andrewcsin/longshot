/* The ocarina's songs as the game recognises them (host/game/ocarina.c), for longshot/game's songPlayed and for the content
   flags a mod binds to "ocarina.sung" (assets/modding/docs/game-events.md#songs, assets/modding/docs/content.md#flags).

   Where the song comes from: the event flows ask the query QueryMelodyTypeForNormal (f_82a7c980) which song the ocarina
   recognised, right after the note-wait action ends, before they branch on it (Dm_SY_Ocarina's song switches). The query
   reads it from the ocarina component (component 0x20 of the actor its global holds, through f_806aac40) at +0x220: 0 to
   12, 13 none (answered as -1). The site ocarina.melody is just after that answer is made (w1), on the game's thread.

   How it was played: an attempt is one run of the note-wait action (ExecuteWaitOcarinaInputCommon, the site
   ocarina.waitStart, hos_oc_starts in host/nn_hid.c). It was played on the buttons when a note button went down during it
   (host/nn_hid.c oc_track: the controller, the keyboard, Longshot's note controls and a mod's presses alike), and heard
   when none did and the game listened on the microphone during the wait (hos_oc_mic_seen, from host/nn_audio_in.c
   hos_mic_listening at each read of the wait: the game stops its streams as it recognises the song; its ocarina
   microphone option on, the Insert menu's Microphone not Off). A song recognised with neither is the buttons'.

   Each attempt is told once, at its first recognised song: the flows ask the query again further on (the result's
   switches), and those are the same song. */
#ifndef LONGSHOT_GAME_OCARINA_H
#define LONGSHOT_GAME_OCARINA_H
#include <stdint.h>

#define GAME_SONGS 13            /* the game's songs, 0 to 12 (modapi/schema's Song, in the game's order) */
#define GAME_OCARINA_SEEN 16     /* songs kept for the next poll */
#define GAME_OCARINA_BINDS 64    /* bound flags, all mods together */

typedef struct {
    int song;        /* 0 to 12 */
    int sung;        /* 1 heard (the microphone), 0 played on the buttons */
} GameSong;

/* The site's part (host/oot_sites.c, ocarina.melody: the game's thread): melody as the query answers it, -1 none */
void game_ocarina_melody(int melody);

/* Songs for longshot/game songPlayed: off, none are kept (one relaxed load at the site). Polled at the acquire phase */
void game_ocarina_watch(int on);
int game_ocarina_watch_on(void);
/* the songs recognised since the last take, oldest first, at most max (more are dropped): their count */
int game_ocarina_take(GameSong *out, int max);

/* The flags set at each recognised song, 1 heard and 0 on the buttons, before the flow goes on: every content flag a
   running mod declared with bind "ocarina.sung" (host/modapi/content.c), by the game's name hash. Replaces the last set;
   n 0: none. Any thread. 1 when published */
int game_ocarina_binds(const uint32_t *hashes, int n);

/* songs told since the start (the tests', and the log's) */
unsigned game_ocarina_songs(void);
#endif
