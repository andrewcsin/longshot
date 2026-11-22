/* The game's live actors (host/game/actors.c): which exist, their type, place and life, as host code and the script API's
   `longshot/actors` (host/modapi/actors.c) see them. What is known of the game's actors and how: docs/dev/reference/actors.md. In short:

     - every actor Link meets is a GameActor (the class the game registers by that name; Link is one too), and each frame
       the game calls one GameActor method per actor (f_82c3d740), on its job threads. The hook site actors.update at its
       entry records each actor it sees (a lock-free set, no call into anything);
     - at the acquire phase (main thread) game_actors_poll turns what was recorded into the list: an actor seen for the
       first time is spawned, one not seen for GAME_ACTORS_GONE_FRAMES frames that saw actors (or whose class is no
       longer GameActor) is removed, one whose life went from above 0 to 0 died. Another actor at a known address (its
       components or life component others, its type or file another or readable for the first time, or dead and alive
       again) is the old one removed and a new one spawned, with a new generation. The game's own creation and deletion of
       actors were not found as hook sites, so spawned and removed are what the frames show, not the game's own moments
       (an actor the game stops updating, frozen out of range, is removed and spawns again when it is updated). The
       events are fired once the list is whole, removed first, then spawned, then died;
     - the type is the name of the actor's resource (its life component's, its LifeParam's name: "Player",
       "Enemy_Octorok", "Pot" for a pot of any file); an actor with no life component (most of a map's) has its actor
       file's name instead, so a type is the file name only where the life's is not there. The file's name is every
       actor's own too (file: [actor + 0x260], "Obj_Pot_A_01", what a spawn asks for and checks its actor by,
       host/game/spawn.c), its text read once an actor (again only when its pointer changes): what tells apart the
       actors of one type (every pot "Pot", every character "NpcCommon"). Its position the three floats at +0x31c
       (metres; Link's, read the same way by host/game/player.c), its life and maximum its life
       component's (the event query QueryActorLife reads them there). Actors without a life component have no life.
     - its rotation (a 3x3 by rows), scale, velocity (its main rigid body's), ground (its character controller's), shown
       (its model's) and its liftable component's state, each where the game's own queries read it (GAME_ACTOR_*_AT
       below); the liftable's changes are the poll's lifted, thrown and dropped. docs/dev/reference/actors.md#the-actors-other-fields.

   Reads are bounded (game_peek) and checked (a name a word, a position finite and within 1e6 m, a rotation a rotation,
   every pointer 8-aligned and offset with game_peek_at, game_guest_at for a write: flags.h), as a deleted or half-built
   actor's memory may be read: never a crash, at worst a value one frame late. Nothing runs with nothing watching: the site is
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
#define GAME_ACTOR_FILE_AT 0x260          /* its actor file's name: a pointer to the text ("Obj_Pot_A_01"; #68's, which a
                                             spawn checks its actor by: host/game/spawn.c actor_alive) */
/* (the rest of the actor's transform and its components, as the game's own event queries read them: build e0f3ccfa,
   docs/dev/reference/actors.md#the-actors-other-fields) */
#define GAME_ACTOR_ROT_AT 0x328           /* its rotation, nine floats, a 3x3 matrix by rows: its local axes are the columns,
                                             forward (+z) the third (QueryActorGetForwardDir reads +0x330, +0x33c, +0x348) */
#define GAME_ACTOR_SCALE_AT 0x34c         /* three floats (ExecuteActorChangeScale's) */
#define GAME_ACTOR_PHYSICS_AT 0x50        /* of the components: the physics; its +0x20, and that one's +0x190 the main rigid
                                             body (QueryPhysicsGetActorVelocity, OneShotPhysicsRigidBodySetVelocityMps) */
#define GAME_PHYSICS_BODIES_AT 0x20
#define GAME_BODIES_MAIN_AT 0x190
#define GAME_BODY_LINEAR_VELOCITY_AT 0xe0 /* three floats, metres a second (its angular velocity follows, at +0xec) */
#define GAME_CCT_STATE_AT 0x48            /* the controller's state record: its +0x58 an index (below 3) into the pointers at
                                             +0x40, whose record's u32 at +0x10 is 0 on the ground (QueryPhysicsCctIsOnGround) */
#define GAME_ACTOR_MODEL_AT 0x260         /* of the components: the model controller; byte +0xe5 shown (OneShotSetModelVisible) */
#define GAME_MODEL_SHOWN_AT 0xe5
#define GAME_MODEL_DIRTY_AT 0x120         /* (its u32 of changes: 0x800 the shown byte's, as the action sets it) */
#define GAME_MODEL_DIRTY_SHOWN 0x800u
#define GAME_ACTOR_LIFTABLE_AT 0x2c0      /* of the components: what Link can lift (pots, rocks, bombs) */
#define GAME_LIFTABLE_ACTIVE_AT 0x28      /* byte, bit 0: the state below is valid (the queries read 10 when not) */
#define GAME_LIFTABLE_STATE_AT 0x2c       /* u32: GAME_LIFT_* (the queries: 2, 3, 4 and 8 bound to the lifter, 6 thrown, 7
                                             fallen, 8 and 9 put away) */
#define GAME_LIFTABLE_THROWN_AT 0x17c     /* three floats: the velocity it was last thrown with (QueryLiftableGetLastCalcedThrownVelocity) */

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
enum {
    GAME_ACTOR_POS = 1u << 0, GAME_ACTOR_HAS_LIFE = 1u << 1, GAME_ACTOR_HAS_MAX_LIFE = 1u << 2,
    GAME_ACTOR_ROT = 1u << 3,        /* rot: a rotation (each column of unit length, at right angles, within 1e-2) */
    GAME_ACTOR_SCALE = 1u << 4,
    GAME_ACTOR_VEL = 1u << 5,        /* its main rigid body's linear velocity */
    GAME_ACTOR_GROUND = 1u << 6,     /* on_ground: its character controller's */
    GAME_ACTOR_SHOWN = 1u << 7,      /* shown: its model controller's */
    GAME_ACTOR_LIFT = 1u << 8,       /* lift: it has a liftable component */
};

/* What a liftable actor is doing (GameActor.lift): its component's state as the game keeps it (the names: the game's
   queries for 1, 2-4 and 8 bound, 6, 7, 8 and 9; the person you work for's notes for the rest). Anything else, or the
   component not active, is FREE */
enum {
    GAME_LIFT_FREE = 0, GAME_LIFT_SETUP = 1, GAME_LIFT_LIFTING = 2, GAME_LIFT_CARRIED = 3, GAME_LIFT_PUTTING_DOWN = 4,
    GAME_LIFT_PUT_DOWN = 5, GAME_LIFT_THROWN = 6, GAME_LIFT_FELL = 7, GAME_LIFT_PUTTING_AWAY = 8, GAME_LIFT_PUT_AWAY = 9,
};
/* bound to its lifter: lifting, carried, putting down or away (QueryLiftableIsBindState's 0x11c) */
#define GAME_LIFT_BOUND(s) ((s) == 2 || (s) == 3 || (s) == 4 || (s) == 8)

typedef struct {
    uint32_t id, generation;     /* the handle: the slot (from 1) and its use; never the actor's address */
    uint64_t address;            /* (the host's own: never handed to a script) */
    char type[GAME_ACTOR_TYPE];  /* "" when it could not be read */
    char file[GAME_ACTOR_TYPE];  /* its actor file's name ([actor + GAME_ACTOR_FILE_AT]); "" when it could not be read */
    uint64_t file_at;            /* (the host's own: the pointer file was read from, so it is read again only when it changes) */
    unsigned have;               /* GAME_ACTOR_* */
    float pos[3];
    int32_t life, max_life;      /* quarter hearts */
    float rot[9];                /* by rows (GAME_ACTOR_ROT_AT) */
    float scale[3];
    float vel[3];                /* metres a second */
    float thrown[3];             /* (GAME_ACTOR_LIFT, lift THROWN) the velocity it was thrown with; all 0 when not read */
    int on_ground, shown, lift;  /* (lift: GAME_LIFT_*) */
    int lift_from;               /* (the poll's: lift at the poll before, for the sink's lifted, thrown and dropped) */
    int64_t first_frame;         /* the poll it was first seen at */
} GameActor;

/* What a poll reports, once its list is whole: the removed first, then the spawned, then those that died, then the
   liftables' changes (lifted, thrown, dropped; any may be NULL). A listener may read the list (game_actors_at,
   game_actors_find): it is this poll's. A liftable's change is its component's state since the last poll: lifted when
   it is bound to its lifter and was not, thrown when it is thrown and was not, dropped when it was bound and is
   neither bound nor thrown now (fell: 1 when the game dropped it, state 7; 0 when it was put down or away) */
typedef struct {
    void (*spawned)(void *user, const GameActor *a);
    void (*removed)(void *user, const GameActor *a);
    void (*died)(void *user, const GameActor *a);
    void (*lifted)(void *user, const GameActor *a);
    void (*thrown)(void *user, const GameActor *a);
    void (*dropped)(void *user, const GameActor *a, int fell);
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

/* The listed actor whose life component that is (as the last poll read it), else NULL: actors.damaged's hits name the
   component (host/game/rules.h GameDamage.target) */
const GameActor *game_actors_by_life(uint64_t life_component);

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
#define GAME_CCT_CHANGE_ROTATION 0x806d8910ULL   /* its rotation's (vtable +0x110, a 3x3 by rows): OneShotCctChangeRotation's */
#define GAME_CCT_CHANGE_ROTATION_SLOT 0x110
#define GAME_CCT_SET_VELOCITY 0x80559cd0ULL      /* its velocity's (vtable +0x78, metres a second): ExecutePhysicsCctSetLinearVelocityMps's */
#define GAME_CCT_SET_VELOCITY_SLOT 0x78
#define GAME_BODY_SET_VELOCITY 0x8014dbe0ULL     /* a rigid body's linear velocity (body, vector, 0): OneShotPhysicsRigidBodySetVelocityMps's */
#define GAME_BODY_SET_TRANSFORM 0x806d21c0ULL    /* a rigid body's transform (body, 3x4 by rows): OneShotPhysicsRigidBodyChangePositionAndRotation's */
#define GAME_ACTOR_WRITES_MAX 256          /* writes pending at once, every mod's together */
#define GAME_ACTOR_WRITE_FRAMES 3          /* frames a write waits for its actor's update before it is dropped */
#define GAME_ACTOR_REGISTER_DAMAGE 0x804a58d0ULL /* registers an internal hit; docs/dev/reference/actors.md */
#define GAME_ACTOR_INTERNAL_DAMAGE_AT 0x1338
#define GAME_ACTOR_DAMAGE_MAX 65535

enum {
    GAME_ACTORS_WRITE_LIFE = 1u << 2,   /* (game_actors_features) life writes: the life component and the site */
    GAME_ACTORS_WRITE_POS = 1u << 3,    /* position writes: the character controller's method is in this build (and, for an
                                           actor without one, the rigid body's transform setter) */
    GAME_ACTORS_WRITE_ROT = 1u << 4,    /* rotation writes: the controller's rotation method */
    GAME_ACTORS_WRITE_VEL = 1u << 5,    /* velocity writes: the controller's or the rigid body's method */
    GAME_ACTORS_WRITE_SHOWN = 1u << 6,  /* shown writes: the model controller's byte, as OneShotSetModelVisible sets it */
    GAME_ACTORS_DAMAGE = 1u << 8,
};
enum {   /* GameActorWrite.what */
    GAME_ACTOR_WRITE_LIFE = 1u << 0, GAME_ACTOR_WRITE_POS = 1u << 1, GAME_ACTOR_WRITE_ROT = 1u << 2,
    GAME_ACTOR_WRITE_VEL = 1u << 3, GAME_ACTOR_WRITE_SHOWN = 1u << 4,
    GAME_ACTOR_WRITE_DAMAGE = 1u << 5, /* a separate, one-shot request: never merged with a setter or another hit */
};
#define GAME_ACTOR_WRITE_ALL 0x3fu

typedef struct {
    uint32_t id, generation;   /* the actor, by its handle in the list */
    uint64_t address;          /* id 0: the actor at this address instead (host code that holds it: Link's, from
                                  game_player_actor; checked a GameActor when queued and again at its site). Never a
                                  script's */
    unsigned what;             /* GAME_ACTOR_WRITE_* */
    int32_t life;              /* quarter hearts, 1 to its maximum */
    int32_t damage;            /* quarter hearts, 1 to GAME_ACTOR_DAMAGE_MAX */
    uint32_t damage_source_id, damage_source_generation; /* the live actor declared as the hit's source */
    float pos[3];              /* metres, finite */
    float rot[9];              /* a rotation, by rows */
    float vel[3];              /* metres a second, finite */
    int shown;                 /* 0 or 1 */
} GameActorWrite;

/* The character controller of an actor whose class moves it with the game's method (GAME_CCT_CHANGE_POSITION at its
   vtable's slot), or 0. Bounded reads: any thread */
uint64_t game_actor_controller(uint64_t actor);
/* Its main rigid body (GAME_BODIES_MAIN_AT), or 0. Bounded reads: any thread */
uint64_t game_actor_body(uint64_t actor);
/* Its model controller (GAME_ACTOR_MODEL_AT), or 0 */
uint64_t game_actor_model(uint64_t actor);
/* A rotation by yaw, pitch and roll (degrees) as the game's 3x3 (by rows): yaw about +y from +z toward +x, pitch up
   from level, roll about the forward axis; and back (0 when m is not a rotation). The convention:
   docs/modding/actors.md#rotation */
void game_rotation_from_angles(double yaw, double pitch, double roll, float m[9]);
int game_rotation_to_angles(const float m[9], double *yaw, double *pitch, double *roll);

/* Whether the listed actor can take that write now (main thread): it is in the list and a GameActor; for life it has a
   life component with a life above 0 and a maximum (a defeated actor is the game's), and it is not Link (his life is
   player.set's, the game's own flag); for
   position and rotation a character controller (game_actor_controller), or a main rigid body and a rotation and position
   read this poll (the body's transform is set whole); for velocity a controller or a main rigid body;
   for shown a model controller. 1 or 0 */
int game_actor_can_write(uint32_t id, uint32_t generation, unsigned what);

/* The actor's life now, as its life component holds it (the value write_life sets; the game copies Link's into the flag
   PlayerStatus.Life each frame): bounded reads, any thread, nothing written. 0 when the actor is not a GameActor or its
   life component cannot be read */
int game_actor_life_now(uint64_t actor, int32_t *life);

/* The frame's writes (main thread, the acquire phase, after the mods' update): each resolved to its actor now (one no
   longer listed is left out; one by address, a GameActor there now with its components), merged with the writes still pending (a later write of the same actor's field wins), and
   published for the actors' next updates. n 0 with nothing pending: nothing is done (the site stays one load). Returns
   how many of w were queued */
int game_actors_writes(const GameActorWrite *w, int n);
/* Writes made and dropped since the start (the tests', and the log's) */
void game_actors_writes_counts(unsigned *made, unsigned *dropped);

/* (the site's inline C, nx2/hooks.py actor_writes: the actor entering its frame, while a table is published) */
void hos_actor_writes(Ctx *c, const void *table, uint64_t actor);

/* ---- lights: a bomb's fuse lit by its own behaviour ----

   Writing a bomb's Shootable component froze its logic (the person you work for's notes); answering its behaviour
   tree's query QueryShootableGetState with 2 for a few frames makes the tree light the fuse itself, and the countdown and
   the blast are the game's (their notes: "confirmed on screen", on their build). The main thread queues a light
   (game_actors_light) and publishes the lit actors as one table, "actors.lights", for GAME_ACTOR_LIGHT_FRAMES frames;
   the inline site actors.lights, at the query's store of its answer, answers 2 for an actor in it (hos_actor_lights)
   and the game's own answer for every other. Nothing published: the site is one relaxed load. docs/dev/reference/actors.md#bombs */
#define GAME_QUERY_SHOOTABLE_STATE 0x82b03400ULL   /* QueryShootableGetState's execute (build e0f3ccfa) */
#define GAME_ACTOR_SHOOTABLE_AT 0x3d0              /* of the components: the Shootable component (that query reads it) */
#define GAME_QUERY_NODE_ACTOR_AT 0x1f0             /* a query node's actor: node +8 -> +8 -> +0x1f0 */
#define GAME_QUERY_ANSWER_AT 0x20                  /* (the node's answer pointer: the site's x0 is the node plus this) */
#define GAME_SHOOTABLE_LIT 2u                      /* the answer that lights a bomb's fuse */
#define GAME_ACTOR_LIGHT_FRAMES 4                  /* frames a light is answered for */
#define GAME_ACTOR_LIGHTS_MAX 64                   /* actors lit at once */
enum { GAME_ACTORS_LIGHT = 1u << 7 };              /* (game_actors_features) the query is in this build */

/* Whether the listed actor can be lit now: a GameActor with a Shootable component (bombs; the query is in their trees).
   Main thread */
int game_actor_can_light(uint32_t id, uint32_t generation);
/* Lights it: answered lit from the next frame for GAME_ACTOR_LIGHT_FRAMES frames (again: from now). 1 when queued, 0
   when it cannot be lit or GAME_ACTOR_LIGHTS_MAX are lit. Main thread, the acquire phase */
int game_actors_light(uint32_t id, uint32_t generation);
/* Once a frame after the mods' update (main thread): publishes the lights queued, ages them, takes the table back when
   the last is done. Nothing lit: nothing done */
void game_actors_lights_frame(void);
/* (the site's inline C, nx2/hooks.py actor_lights: slot is the query node's address plus GAME_QUERY_ANSWER_AT, state
   the game's answer; returns the answer to store) */
uint32_t hos_actor_lights(Ctx *c, const void *table, uint64_t slot, uint32_t state);

#endif
