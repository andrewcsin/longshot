/* The game's live actors (host/game/actors.c): which exist, their type, place and life, as host code and the script API's
   `longshot/actors` (host/modapi/actors.c) see them. What is known of the game's actors and how: docs/dev/reference/actors.md. In short:

     - every actor Link meets is a GameActor (the class the game registers by that name; Link is one too), and each frame
       the game calls one GameActor method per actor (f_82c3d740), on its job threads. The hook site actors.update at its
       entry records each actor it sees (a lock-free set, no call into anything);
     - at the acquire phase (main thread) game_actors_poll turns what was recorded into the list: an actor seen for the
       first time is spawned, one not seen for GAME_ACTORS_GONE_FRAMES frames that saw actors (or whose class is no
       longer GameActor) is removed, one whose life went from above 0 to 0 died. Another actor at a known address (its
       components or life component others, its type another or readable for the first time, or dead and alive again)
       is the old one removed and a new one spawned, with a new generation. The game's own creation and deletion of
       actors were not found as hook sites, so spawned and removed are what the frames show, not the game's own moments
       (an actor the game stops updating, frozen out of range, is removed and spawns again when it is updated). The
       events are fired once the list is whole, removed first, then spawned, then died;
     - the type is the name of the actor's resource (its life component's: "Player", "Enemy_Octorok"), its position the
       three floats at +0x31c (metres; Link's, read the same way by host/game/player.c), its life and maximum its life
       component's (the event query QueryActorLife reads them there). Actors without a life component have no life.

   Reads are bounded (game_peek) and checked (a name a word, a position finite and within 1e6 m), as a deleted actor's
   memory may be read: never a crash, at worst a value one frame late. Nothing runs with nothing watching: the site is
   off and nothing is read until game_actors_watch(1) (parity gate 5). tests/test_game_actors.py checks the record and
   the poll over made-up guest memory (tests/game_actors_test.c). */
#ifndef LONGSHOT_GAME_ACTORS_H
#define LONGSHOT_GAME_ACTORS_H
#include <stdint.h>

#define GAME_ACTOR_UPDATE 0x82c3d740ULL   /* GameActor's method the site actors.update is at (build e0f3ccfa) */
#define GAME_ACTOR_VTABLE 0x84b45e18ULL   /* GameActor's class (host/game/player.h GAME_PLAYER_VTABLE: Link's is the same) */
#define GAME_ACTOR_COMPONENTS_AT 0x270    /* its components; the life component at +0x2b8 of them */
#define GAME_ACTOR_LIFE_COMPONENT_AT 0x2b8
#define GAME_ACTOR_POS_AT 0x31c           /* three floats, metres */

#define GAME_ACTORS_MAX 1024              /* actors the list holds at once; more are counted and said once */
#define GAME_ACTORS_GONE_FRAMES 3         /* frames that saw actors without this one before it is removed */
#define GAME_ACTOR_TYPE 64                /* a type's name, its NUL included */

/* What this build provides (bits of game_actors_features) */
enum {
    GAME_ACTORS_LIST = 1u << 0,   /* the list, spawned and removed: GameActor's method is in this build */
    GAME_ACTORS_LIFE = 1u << 1,   /* life, maximum, died: the life component's layout is this build's */
};
unsigned game_actors_features(void);

/* What a field of GameActor holds (its `have` bits) */
enum { GAME_ACTOR_POS = 1u << 0, GAME_ACTOR_HAS_LIFE = 1u << 1, GAME_ACTOR_HAS_MAX_LIFE = 1u << 2 };

typedef struct {
    uint32_t id, generation;     /* the handle: the slot (from 1) and its use; never the actor's address */
    uint64_t address;            /* (the host's own: never handed to a script) */
    char type[GAME_ACTOR_TYPE];  /* "" when it could not be read */
    unsigned have;               /* GAME_ACTOR_* */
    float pos[3];
    int32_t life, max_life;      /* quarter hearts */
    int64_t first_frame;         /* the poll it was first seen at */
} GameActor;

/* What a poll reports, once its list is whole: the removed first, then the spawned, then those that died (any may be
   NULL). A listener may read the list (game_actors_at, game_actors_find): it is this poll's */
typedef struct {
    void (*spawned)(void *user, const GameActor *a);
    void (*removed)(void *user, const GameActor *a);
    void (*died)(void *user, const GameActor *a);
} GameActorsSink;

/* Turns the site and the poll on or off. Off: the list is emptied (no events), and the next on starts from nothing, so
   each actor live then is spawned again. Main thread */
void game_actors_watch(int on);
int game_actors_watching(void);

/* What the site recorded since the last poll, made into the list (main thread, the acquire phase). frame: the game
   frame's number, kept as each new actor's first_frame */
void game_actors_poll(const GameActorsSink *sink, void *user, int64_t frame);

/* The list as the last poll made it, in the order the actors were first seen */
int game_actors_count(void);
const GameActor *game_actors_at(int i);
/* The actor of that handle while it is in the list, else NULL */
const GameActor *game_actors_find(uint32_t id, uint32_t generation);

/* (the site's callback, for the tests: records c->x[0]) */
typedef struct GuestContext Ctx;
int game_actors_site_update(Ctx *c);

/* ---- writes: an actor's life and position, made on the actor's own thread ----

   A write is never made from the main thread: the actor's own update runs on the game's job threads through the acquire
   phase, so a store from there would race it. The main thread queues the frame's writes instead (game_actors_writes,
   after every mod's update) and publishes them as one table, "actors.writes" (host/game/sites.def's HOS_TABLE line); the
   inline site actors.write, at the entry of GameActor's per-frame method (the instruction actors.update records at),
   looks the actor up in it and makes the write there, on the thread about to update it, before anything of that frame's
   update (the frame's hits are applied on top: f_804bd8c0 runs later in the same method). With no table published the
   site costs one relaxed load.

     - life: the life component's life parameter, with a compare-and-swap (the game's own writes of it are
       compare-and-swaps: docs/dev/reference/actors.md), held to the maximum read then;
     - position: the actor's character controller moved by its own method (the vtable slot that
       OneShotPhysicsCctChangePosition and the Debug tab's flight call, f_806d2530), with game_call on the actor's
       thread. An actor without one (no controller, or a class with another method there) is not moved:
       game_actor_can_write says so at the call.

   A write the actor's update has not taken within GAME_ACTOR_WRITE_FRAMES frames (the actor frozen, or gone) is
   dropped. Each is taken at most once, by one thread: a ticket per entry, compare-and-swapped. */
#define GAME_CCT_CHANGE_POSITION 0x806d2530ULL   /* the character controller's method at vtable +0xe8 (build e0f3ccfa) */
#define GAME_CCT_CHANGE_POSITION_SLOT 0xe8
#define GAME_ACTOR_WRITES_MAX 256          /* writes pending at once, every mod's together */
#define GAME_ACTOR_WRITE_FRAMES 3          /* frames a write waits for its actor's update before it is dropped */

enum {
    GAME_ACTORS_WRITE_LIFE = 1u << 2,   /* (game_actors_features) life writes: the life component and the site */
    GAME_ACTORS_WRITE_POS = 1u << 3,    /* position writes: the character controller's method is in this build */
};
enum { GAME_ACTOR_WRITE_LIFE = 1u << 0, GAME_ACTOR_WRITE_POS = 1u << 1 };   /* GameActorWrite.what */

typedef struct {
    uint32_t id, generation;   /* the actor, by its handle in the list */
    unsigned what;             /* GAME_ACTOR_WRITE_* */
    int32_t life;              /* quarter hearts, 1 to its maximum */
    float pos[3];              /* metres, finite */
} GameActorWrite;

/* The character controller of an actor whose class moves it with the game's method (GAME_CCT_CHANGE_POSITION at its
   vtable's slot), or 0. Bounded reads: any thread */
uint64_t game_actor_controller(uint64_t actor);

/* Whether the listed actor can take that write now (main thread): it is in the list and a GameActor; for life it has a
   life component with a life above 0 and a maximum (a defeated actor is the game's), and it is not Link (his life is
   player.set's, the game's own flag); for
   position a character controller (game_actor_controller). 1 or 0 */
int game_actor_can_write(uint32_t id, uint32_t generation, unsigned what);

/* The frame's writes (main thread, the acquire phase, after the mods' update): each resolved to its actor now (one no
   longer listed is left out), merged with the writes still pending (a later write of the same actor's field wins), and
   published for the actors' next updates. n 0 with nothing pending: nothing is done (the site stays one load). Returns
   how many of w were queued */
int game_actors_writes(const GameActorWrite *w, int n);
/* Writes made and dropped since the start (the tests', and the log's) */
void game_actors_writes_counts(unsigned *made, unsigned *dropped);

/* (the site's inline C, nx2/hooks.py actor_writes: the actor entering its frame, while a table is published) */
void hos_actor_writes(Ctx *c, const void *table, uint64_t actor);

#endif
