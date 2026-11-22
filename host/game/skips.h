/* The mods' skipped events, on the game's side (host/game/skips.c): rules.skips of longshot/rules (host/modapi/rules.c),
   applied where Skip opening is (host/oot_sites.c's opening.* sites over host/hos_main.c hos_oot_opening), by the same
   means, for any one-shot event a mod names.

   What the game does (docs/dev/reference/hooks.md's opening sites, host/game/sites/<build>/sites.toml): a sequence asks for a
   one-shot event by name (opening.request, f_80d9a820: its name at the request's arg + 6800); the event's timelines then
   start (opening.timeline, f_83b5bfb0: a non-zero answer leaves one unstarted; x1 points at the timeline's name, x0 the
   player); and the event's script asks whether the latest event was skipped (opening.skipQuery, f_80de6cb0: a non-zero
   answer has set x0, the answer, itself). Skip opening answers that the opening's events were skipped and leaves their
   timelines unstarted, clearing bit 0 of the player's +0xf25 (the hold its timelines would have let go). A skip here is
   that, for every timeline started while an event a mod named is the latest one asked for: armed by its request, off at
   the next request of another name and once no event plays (hos_oot_lift_player's reset). The event's script then takes
   its own branch for a skipped event: what it sets when the player skips it (the game's own skip, where it has one).

   With no table published (no mod skips anything) each site reads one pointer (two atomics) and goes on as before. */
#ifndef LONGSHOT_GAME_SKIPS_H
#define LONGSHOT_GAME_SKIPS_H
#include <stdint.h>

#define GAME_SKIP_NAME 80     /* an event's name, its NUL included */
#define GAME_SKIPS_MAX 256    /* names in one table */
#define GAME_SKIP_REQUEST_NAME_AT 6800   /* (opening.request: the event's name pointer at the request's arg + 6800) */
#define GAME_SKIP_PLAYER_HOLD_AT 0xf25   /* (opening.timeline: bit 0 of the player's +0xf25, cleared for a skipped timeline) */

/* The names skipped from now on (n 0: none). Copied; any thread. 1 when published */
int game_skips_set(const char (*names)[GAME_SKIP_NAME], int n);

/* (host/oot_sites.c) The sites' part: mode 0 a request (x1 its arg; always 0: the request goes on), 1 a timeline's start
   (x0 the player, x1 a pointer to its name; 1: leave it unstarted), 2 the skip query (1: answered, x0 set), 3 no event
   plays any more (the arm is dropped). -1 when no mod skips anything (the caller goes on to Skip opening) */
typedef struct GuestContext Ctx;
int game_skips_site(Ctx *c, int mode);

/* Events skipped since the start (the tests', and the log's) */
unsigned game_skips_done(void);
#endif
