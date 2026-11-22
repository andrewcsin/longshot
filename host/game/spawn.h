/* The actor spawner (host/game/spawn.c): an actor of the game asked for by its file name at a place, taken into the
   map once the game has made it, and removed again, the game's own way. Shared host code: the script API's
   actors.spawn and actors.remove (host/modapi/spawn.c) use it today, and co-op's world events can use the same calls.

   Taken from pull request #68 (co-op, by mooki: host/oot_coop_players.c and host/oot_coop_world.c, where the other
   players' bodies are made this way and the calls were proven in two-game runs), cut down to the create, the take,
   the drop, the cancel of a pending create, the delete and the placement, and #68's gating, with the same routines in
   the same order (docs/dev/reference/actors.md#spawning has them):

     - the create request f_80392a70(the actor manager [0x84eb1888], x1 the address of the actor file name's pointer,
       x2 a placement, x3 a cell the game puts its request into, w4 1, x5..x7 0; on the stack a byte 0, a pointer to an
       outcome word, 0). The game loads Pack/Actor/<name>.pack and makes the actor over the next frames;
     - the request's state (the low 16 bits of its first word): 3 made, then taken with f_8038fbd0(request, 1, 0);
       4 given up (dropped, f_8038fde0); 5 and 6 failed (cancelled);
     - a request whose actor is not taken yet is cancelled: found in the queue of pending creates (f_80b4e020 over
       [[0x84eb0d90] + 0x458], matcher {vtable 0x84c795e0, the request cell's address}) and freed (f_80b4e6e0), else its
       actor deleted (f_80b4e2e0(request, 1));
     - a taken actor is placed with the engine's transform setter f_80c8fd60(actor, a 3x4 by rows, 0) and its own copies
       of the place (+0x31c, +0x328, +0x2ec, +0x2f8), and removed with the generic delete f_800c6490(actor, 0), only
       while it is still the one made (its number +0x18 and file name [+0x260] as at the take, its state 3 or 4).

   The same create is the one the game's own equipment uses: f_82e17b20 (OneShotEquipmentUserRequestCreateDynamicEquipment
   IfUnequipped's) calls f_80392a70 directly, and replacing a piece reaches f_800c6490 (read from the lifted code, not
   run). A taken actor is only touched again after spawn.c's actor_alive, the engine's stale-handle test.

   Where it runs: every call into the game is made from Link's own update (host/hos_main.c hos_oot_lift_player calls
   game_spawn_link_update), on the guest worker that updates him, as #68 makes its bodies and as the game's own actors
   ask for actors from their updates. The main thread only fills a slot and flips its state; Link's update does the
   rest and says what came of it. Nothing is asked for while nobody asked: with every slot free, Link's update reads
   one word and returns (parity gate 5).

   The gate (#68's, host/oot_coop.c gate() and host/oot_coop_players.c update()), read in Link's update:
     closed  the caller says no save is played (game_spawn_play: the script API's game mode and save; co-op's own
             presence gate when it lands), a save is loading (the Bool 0xf5deef0a), a scene change is in progress
             (the Bools 0x9a9506e7, 0xf8633c7f, 0xf96989b6, 0xe19dfdd6), or the play clock (the UInt 0xe573f564) has
             not ticked since it was first read or since it jumped (a save loaded): what was asked or made is removed
             at once, as #68 removes its bodies at a map change or a load, and nothing new is asked;
     held    the play clock stood for CLOCK_MS (a menu, a pause), or an event plays (EventMgr +104), or there is no
             event manager to ask: nothing is asked, taken, placed or removed; what exists stays;
     active  everything else: requests are asked for, followed, taken, placed and removed.

   On another build of the game than e0f3ccfa, or with one of the routines missing from the image, nothing is offered
   (game_spawn_features 0), as #68 shows no bodies then. */
#ifndef LONGSHOT_GAME_SPAWN_H
#define LONGSHOT_GAME_SPAWN_H
#include <stdint.h>

#define GAME_SPAWN_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   /* (#68's PLAYERS_BUILD) */
#define GAME_SPAWN_ACTOR_MGR 0x84eb1888ULL     /* [..]: the actor manager, the create request's x0 */
#define GAME_SPAWN_ACTOR_SYS 0x84eb0d90ULL     /* [..] + 0x458: the queue of pending creates */
#define GAME_SPAWN_MATCH_VTBL 0x84c795e0ULL    /* the matcher that finds a pending create by its request cell */
#define GAME_SPAWN_EMPTY_TEXT 0x83f04f8cULL    /* "" in the game's read-only data (the placement's +0x40) */
#define GAME_SPAWN_CREATE_FN 0x80392a70ULL
#define GAME_SPAWN_TAKE_FN 0x8038fbd0ULL
#define GAME_SPAWN_DROP_FN 0x8038fde0ULL
#define GAME_SPAWN_QUEUE_FIND_FN 0x80b4e020ULL
#define GAME_SPAWN_REQUEST_FREE_FN 0x80b4e6e0ULL
#define GAME_SPAWN_REQUEST_DELETE_FN 0x80b4e2e0ULL
#define GAME_SPAWN_ACTOR_DELETE_FN 0x800c6490ULL
#define GAME_SPAWN_SET_MTX_FN 0x80c8fd60ULL
/* (#68's gate: host/oot_coop.c's flags, read through host/game/flags.h) */
#define GAME_SPAWN_F_PLAY_CLOCK 0xe573f564u    /* UInt: the save's total play time, in seconds */
#define GAME_SPAWN_F_LOADING 0xf5deef0au       /* Bool: a save is being loaded */
#define GAME_SPAWN_CLOCK_MS 2500               /* the clock stood this long: held (a menu, a pause) */
#define GAME_SPAWN_ASK_MS 20000                /* a request not made in this long is cancelled (#68's ASK_MS) */
#define GAME_SPAWN_AGAIN_MS 2000               /* a slot's cells are not asked with again for this long (#68's AGAIN_MS) */

#define GAME_SPAWN_SLOTS 64                    /* requests and actors at once, every user's together */
#define GAME_SPAWN_NAME 64                     /* an actor file's name, its NUL included (#68's NAME_MAX_LEN + 1) */

enum { GAME_SPAWN_ON = 1u << 0 };   /* (game_spawn_features) the build and every routine above are this build's */
unsigned game_spawn_features(void);

/* What a slot is, as game_spawn_poll tells it */
typedef enum {
    GAME_SPAWN_NONE = 0,    /* free, or not a slot */
    GAME_SPAWN_WAITING,     /* asked of the spawner: not made yet (or not asked of the game yet: the gate is shut) */
    GAME_SPAWN_MADE,        /* the game made the actor and it was taken: in the map */
    GAME_SPAWN_ENDED,       /* over (why says how): game_spawn_release frees the slot */
} GameSpawnState;

/* Why a slot ended */
typedef enum {
    GAME_SPAWN_WHY_NONE = 0,
    GAME_SPAWN_WHY_REFUSED,     /* the create request was not taken (its answer's bit 0) */
    GAME_SPAWN_WHY_GIVEN_UP,    /* the game gave the request up (state 4: dropped) */
    GAME_SPAWN_WHY_FAILED,      /* the request failed (state 5 or 6: cancelled) */
    GAME_SPAWN_WHY_TIMEOUT,     /* not made within GAME_SPAWN_ASK_MS of the ask (cancelled) */
    GAME_SPAWN_WHY_CANCELLED,   /* removed before it was made (cancelled, or never asked of the game) */
    GAME_SPAWN_WHY_REMOVED,     /* removed as asked: deleted */
    GAME_SPAWN_WHY_CLOSED,      /* play stopped (a map change, a load, the title screen): cancelled or deleted */
    GAME_SPAWN_WHY_GONE,        /* the game removed the actor itself (killed, or gone with its map) */
    GAME_SPAWN_WHY_NO_MEMORY,   /* the request cells could not be allocated */
} GameSpawnWhy;

typedef struct {
    GameSpawnState state;
    GameSpawnWhy why;           /* (GAME_SPAWN_ENDED) */
    uint64_t actor;             /* (GAME_SPAWN_MADE; kept after it ends) its address: the host's own, never a script's */
    uint32_t actor_id;          /* its number (+0x18) at the take */
} GameSpawnInfo;

/* ---- the main thread's side (any one thread: the script API's acquire phase) ---- */

/* Asks for an actor of file name type (1 to 63 letters, digits and '_') at pos (metres) turned by rot (a 3x3 by rows,
   as host/game/actors.h game_rotation_from_angles makes it). The slot (1 to GAME_SPAWN_SLOTS), or 0: the build has no
   spawner, the name is not one, or no slot is free. Asked of the game at Link's next active update */
int game_spawn_ask(const char *type, const float pos[3], const float rot[9]);
/* The slot's request cancelled or its actor deleted, at Link's next active update (or, while play is closed, the next
   one after it opens again: by then the game removed it, and the slot ends GONE or CLOSED). Once a slot */
void game_spawn_remove(int slot);
/* What the slot is now into *out (may be NULL): its state */
GameSpawnState game_spawn_poll(int slot, GameSpawnInfo *out);
/* An ENDED slot freed (its cells are asked with again only after GAME_SPAWN_AGAIN_MS). Nothing for another state */
void game_spawn_release(int slot);
/* Whether a save is played, as the caller tells it each frame while it has slots (the gate's first input): 0 closes
   the gate. Co-op passes its own presence gate here when it lands */
void game_spawn_play(int played);
/* Slots in use (not free) */
int game_spawn_busy(void);

/* ---- Link's update (host/hos_main.c hos_oot_lift_player: the guest worker that updates him; c its context) ---- */
typedef struct GuestContext Ctx;
void game_spawn_link_update(Ctx *c);

/* ---- the gate, as a function of what was read (for the tests) ---- */
typedef enum { GAME_SPAWN_CLOSED, GAME_SPAWN_HELD, GAME_SPAWN_ACTIVE } GameSpawnGate;
typedef struct {
    int played;        /* game_spawn_play's */
    int loading;       /* the Bool F_LOADING */
    unsigned moving;   /* the scene-change Bools set, a bit each */
    int clock_seen;    /* the play clock ticked since it was first read, or since it last jumped */
    int64_t clock_age_ms;   /* since that tick */
    int event;         /* 1 an event plays, 0 none, -1 no event manager to ask */
} GameSpawnGateIn;
GameSpawnGate game_spawn_gate(const GameSpawnGateIn *in);

/* Counts since the start: asked of the game, made, removed by request, removed at a close, found gone, failed */
typedef struct { unsigned asked, made, removed, closed, gone, failed; } GameSpawnCounts;
void game_spawn_counts(GameSpawnCounts *out);

#endif
