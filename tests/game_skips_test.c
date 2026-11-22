/* The mods' skipped events (host/game/skips.c) over made-up guest memory, for tests/test_game_skips.py: a request's arg
   with its event's name at +6800, a timeline's player with its hold byte at +0xf25, the skip query's x0, built from the
   offsets written out here rather than skips.h's names, so a wrong offset there fails. Nothing of the game. */
#include "hos.h"
#include "game/flags.h"
#include "game/skips.h"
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

extern const void *volatile hos_event_skips_table;
volatile uint32_t hos_table_readers_events_skips;
static int npublished;
int hos_table_publish(const char *name, const void *table) {
    CHECK(!strcmp(name, "events.skips"));
    __atomic_store_n(&hos_event_skips_table, table, __ATOMIC_SEQ_CST);   /* (the old one kept: never freed here) */
    npublished++;
    return 1;
}

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
#define ARG (HEAP + 0x1000)
#define NAME_AT (HEAP + 0x8000)
#define PLAYER (HEAP + 0x20000)
static void request(Ctx *c, const char *name) {
    memset(c, 0, sizeof *c);
    strcpy((char *)hos_guest_range(NAME_AT, 80), name);
    put64(ARG + 6800, NAME_AT);   /* (the request's arg: its event's name pointer at +6800) */
    c->x[1] = ARG;
}

int main(void) {
    Ctx c;
    /* no table: every mode says so (-1), nothing read or written */
    request(&c, "Ev_Skipped");
    CHECK(game_skips_site(&c, 0) == -1 && game_skips_site(&c, 1) == -1 && game_skips_site(&c, 2) == -1 && game_skips_site(&c, 3) == -1);

    char names[2][GAME_SKIP_NAME] = {"Ev_Skipped", "Ev_Other"};
    CHECK(game_skips_set((const char (*)[GAME_SKIP_NAME])names, 2) == 1 && npublished == 1 && hos_event_skips_table);
    /* a request of another name: not armed; a timeline starts, the query is not answered */
    request(&c, "Ev_Played");
    CHECK(game_skips_site(&c, 0) == 0);
    c.x[0] = PLAYER;
    *(uint8_t *)hos_guest_range(PLAYER + 0xf25, 1) = 0x3;
    CHECK(game_skips_site(&c, 1) == 0 && *(uint8_t *)hos_guest_range(PLAYER + 0xf25, 1) == 0x3);
    CHECK(game_skips_site(&c, 2) == 0);
    /* a request a mod skips: armed (logged once); its timelines left unstarted, the hold's bit 0 cleared; the query
       answered "skipped" in x0 */
    request(&c, "Ev_Skipped");
    CHECK(game_skips_site(&c, 0) == 0 && logs == 1);
    CHECK(game_skips_site(&c, 0) == 0 && logs == 1);   /* (asked again: still armed, said once) */
    c.x[0] = PLAYER;
    CHECK(game_skips_site(&c, 1) == 1 && *(uint8_t *)hos_guest_range(PLAYER + 0xf25, 1) == 0x2 && game_skips_done() == 1);
    c.x[0] = 0;
    CHECK(game_skips_site(&c, 1) == 1 && game_skips_done() == 2);   /* (no player: nothing written, still unstarted) */
    c.x[0] = 7;
    CHECK(game_skips_site(&c, 2) == 1 && c.x[0] == 1);
    /* no event plays any more: disarmed */
    CHECK(game_skips_site(&c, 3) == 0);
    CHECK(game_skips_site(&c, 1) == 0 && game_skips_site(&c, 2) == 0);
    /* armed, then another name asked for: disarmed; an unreadable name changes nothing */
    request(&c, "Ev_Other");
    CHECK(game_skips_site(&c, 0) == 0 && game_skips_site(&c, 2) == 1);
    request(&c, "Ev_Played");
    CHECK(game_skips_site(&c, 0) == 0 && game_skips_site(&c, 2) == 0);
    request(&c, "Ev_Skipped");
    game_skips_site(&c, 0);
    c.x[1] = 0x10;   /* (a null page's arg: no name read) */
    CHECK(game_skips_site(&c, 0) == 0 && game_skips_site(&c, 2) == 1);
    /* the table taken back: the sites say none again */
    CHECK(game_skips_set(NULL, 0) == 1 && !hos_event_skips_table);
    CHECK(game_skips_site(&c, 2) == -1 && game_skips_site(&c, 3) == -1);
    CHECK(hos_table_readers_events_skips == 0);
    puts("game skips: ok");
    return 0;
}
