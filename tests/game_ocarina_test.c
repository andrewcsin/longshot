/* The ocarina's songs (host/game/ocarina.c) without a game, for tests/test_game_ocarina.py: the attempt counter, the note
   buttons' mark and the microphone stood in for (host/nn_hid.c's and host/nn_audio_in.c's), the flags service's two calls
   recorded. Nothing of the game. */
#include "hos.h"
#include "game/flags.h"
#include "game/ocarina.h"
#include "game/sites.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
static int logs;
void hos_log(const char *fmt, ...) { (void)fmt; logs++; }

volatile int hos_oc_buttons_used, hos_oc_mic_seen;   /* (host/nn_hid.c's, per try) */
volatile unsigned hos_oc_starts;

extern const void *volatile hos_ocarina_sung_table;
volatile uint32_t hos_table_readers_ocarina_sung;
int hos_table_publish(const char *name, const void *table) {
    CHECK(!strcmp(name, "ocarina.sung"));
    __atomic_store_n(&hos_ocarina_sung_table, table, __ATOMIC_SEQ_CST);   /* (the old one kept: never freed here) */
    return 1;
}

/* the flags service: a GameDataMgr there or not, and each bool written */
static uint64_t mgr = 0x1000;
static struct { uint32_t hash; int value; } wrote[16];
static int nwrote;
uint64_t game_flags_mgr(void) { return mgr; }
int game_flag_set_bool(uint64_t m, uint32_t hash, int value) {
    CHECK(m == mgr && nwrote < 16);
    wrote[nwrote].hash = hash, wrote[nwrote++].value = value;
    return 1;
}

static void attempt(int buttons, int listened) { hos_oc_starts++, hos_oc_buttons_used = buttons, hos_oc_mic_seen = listened; }

int main(void) {
    GameSong got[GAME_OCARINA_SEEN + 4];
    /* no song: the flows ask before one too (-1), and 13 is none: nothing told */
    attempt(0, 1);
    game_ocarina_melody(-1), game_ocarina_melody(13), game_ocarina_melody(GAME_SONGS);
    CHECK(game_ocarina_songs() == 0 && logs == 0);

    /* a song with no flag bound and nobody watching: told (counted, logged), nothing kept or written */
    game_ocarina_melody(3);
    CHECK(game_ocarina_songs() == 1 && logs == 1 && nwrote == 0 && game_ocarina_take(got, GAME_OCARINA_SEEN) == 0);

    /* watched, two flags bound: a sung song (no note button, the microphone on) sets both true before the flow goes on,
       and is kept for the poll */
    const uint32_t binds[2] = {0x11111111u, 0x22222222u};
    CHECK(game_ocarina_binds(binds, 2) == 1);
    game_ocarina_watch(1);
    CHECK(game_ocarina_watch_on());
    attempt(0, 1);
    game_ocarina_melody(6);
    CHECK(nwrote == 2 && wrote[0].hash == binds[0] && wrote[0].value == 1 && wrote[1].hash == binds[1] && wrote[1].value == 1);
    /* the result's switches ask again in the same attempt: told once */
    game_ocarina_melody(6), game_ocarina_melody(6);
    CHECK(nwrote == 2 && game_ocarina_songs() == 2);
    CHECK(game_ocarina_take(got, GAME_OCARINA_SEEN) == 1 && got[0].song == 6 && got[0].sung == 1);
    CHECK(game_ocarina_take(got, GAME_OCARINA_SEEN) == 0);   /* (taken: gone) */

    /* a note button during the try: the buttons', even with the microphone on */
    nwrote = 0;
    attempt(1, 1);
    game_ocarina_melody(12);
    CHECK(nwrote == 2 && wrote[0].value == 0 && wrote[1].value == 0);
    /* no note button and the microphone off (a recall, a mod's song): the buttons' too */
    nwrote = 0;
    attempt(0, 0);
    game_ocarina_melody(0);
    CHECK(nwrote == 2 && wrote[0].value == 0);
    CHECK(game_ocarina_take(got, GAME_OCARINA_SEEN) == 2 && got[0].song == 12 && !got[0].sung && got[1].song == 0 && !got[1].sung);

    /* more songs than the poll keeps: the first GAME_OCARINA_SEEN, the rest dropped (still told and written) */
    for (int i = 0; i < GAME_OCARINA_SEEN + 3; i++) nwrote = 0, attempt(0, 1), game_ocarina_melody(i % GAME_SONGS);
    CHECK(nwrote == 2 && wrote[0].value == 1);
    CHECK(game_ocarina_take(got, GAME_OCARINA_SEEN + 4) == GAME_OCARINA_SEEN && got[0].song == 0 && got[1].song == 1);

    /* watched no more: nothing kept, what was kept dropped */
    attempt(0, 1), game_ocarina_melody(4);
    game_ocarina_watch(0);
    CHECK(!game_ocarina_watch_on() && game_ocarina_take(got, GAME_OCARINA_SEEN) == 0);
    attempt(0, 1), game_ocarina_melody(5);
    CHECK(game_ocarina_take(got, GAME_OCARINA_SEEN) == 0);

    /* no flag bound any more: none written; no GameDataMgr yet: none written either */
    CHECK(game_ocarina_binds(NULL, 0) == 1 && !hos_ocarina_sung_table);
    nwrote = 0;
    attempt(0, 1), game_ocarina_melody(2);
    CHECK(nwrote == 0);
    CHECK(game_ocarina_binds(binds, 1) == 1);
    mgr = 0;
    attempt(0, 1), game_ocarina_melody(2);
    CHECK(nwrote == 0);
    CHECK(hos_table_readers_ocarina_sung == 0);   /* (every read of the table left it) */
    printf("ok\n");
    return 0;
}
