/* Rays against the game's own collision (host/game/world.c): the game's synchronous ray query, run on the calling
   thread under the physics world's lock, taken only when that never waits long. Shared host code: the script API's
   `world.ray` and `world.rayAll` (host/modapi/world.c). What was read of the game and how sure it is:
   docs/dev/reference/world.md.

   The game (build e0f3ccfa, read from the code and run):

     - the query is a 0x180-byte object the caller builds on its stack: the game builds it inline at every one of its
       ray casts (about 60 places, the "ground under a point" check f_80e865e0 among them; there is no constructor to
       call). Its vtable, the start at +0x08 and the end at +0x14 (metres), and a collision filter at +0x128: the ray's
       own layer (+0x130, low 6 bits; 3, the player's, as the game's checks), a collision group to pass through (+0x134,
       with bit 12 of +0x130: f_80e86ac0, from a rigid body's f_803f2dd0), the entity layers it hits (+0x138, a bit a
       layer) and the sub-layers (+0x140). Its outputs: a hit byte at +0x20, the position at +0x24, the normal at +0x30,
       the hit body's handle at +0x120 (-1 before a hit; the handle a rigid body has at [[body +0x78] +8], f_8121dd00)
       and the hit's shape key at +0x58;
     - the layers, the game's own names (their order in the binary, each checked in a run by a single-bit sweep where
       marked *): 0 Object, 1 SmallObject, 2 GroundObject, 3 Player*, 4 Character*, 5 Water*, 6 GroundHighRes*,
       7 GroundHighResSmooth*, 8 GroundHighResRough*, 9 GroundStaticTree, 10 HitOnlyGround, 11 CharacterSight,
       12 CameraSight, 13 CameraBody, 14 NoHit, 15 CustomReceiver, ... (22 in all). Furniture and the fixed scenery are
       GroundHighRes; doors and the like Object. The invisible walls answer no ray: a run cast at the Kokiri Forest's
       (FldObj_AirWall_Player_GenerateNavMesh, by their placements) with every entity layer, every sub-layer, every
       layer of the ray's own and in both of the manager's worlds, and met only terrain and a character;
     - the executor (f_80e86730) finds the physics world ([[runtime +0xc0] +0xc8]), takes the world's lock shared (its
       vtable +0x18, f_81211350), runs the query (Havok's hknpWorld::castRay, the closest hit) and lets the lock go
       (+0x20, f_81213110);
     - the lock: a mutex at world +0x88, a condition variable at +0xa8 and a state word at +0xb0: 0 free, 0x10000 and a
       count with readers (1 a reader for a thread of priority 16 or less, 0x400 for one above), the writer's thread
       above that. A writer (the physics step, f_838d0080; a body's add, move or removal) holds the mutex from its
       lock to its unlock. A reader goes from 0 to reading under the mutex; while others read, a reader of priority
       16 or less adds itself with a compare-and-swap, no mutex; one above 16 holds the mutex while it reads. The game
       has no try-lock for it.

   Taken here without a wait that could hang (game_world_cast): the reader's count goes in as the game's own lock would
   put it, by a compare-and-swap while others read, or under a TryLockMutex (the host's HLE, host/nn_os_sync.c) from 0;
   held so, the executor's own shared lock (nested) takes the game's fast path, and the game's own unlock lets it go.
   A writer holding it: tried again for 50 us, then once a frame a 1 ms sleep with the core given up (no CPU), then
   "busy". */
#ifndef LONGSHOT_GAME_WORLD_H
#define LONGSHOT_GAME_WORLD_H
#include <stdint.h>

#define GAME_WORLD_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define GAME_RUNTIME_SLOT 0x84ea7ff0ULL        /* the game's runtime object's pointer (f_838cff90 reads it there) */
#define GAME_RUNTIME_TLS_SLOT_AT 0x38          /* the TLS slot of the game's thread record (the lock reads a priority there) */
#define GAME_RUNTIME_PHYSICS_AT 0xc0           /* the physics manager */
#define GAME_PHYSICS_WORLD_AT 0xc8             /* its world 0 (f_838d01d0) */
#define GAME_THREAD_RECORD_THREAD_AT 0x30      /* a thread record's own thread (0: the lock asks nn::os) */
#define GAME_THREAD_RECORD_INFO_AT 0x28        /* its info: the priority, a u32 at +0xd0 */
#define GAME_THREAD_INFO_PRIORITY_AT 0xd0
#define GAME_WORLD_LOCK_MUTEX_AT 0x88          /* the world's lock: its mutex, condition variable and state word */
#define GAME_WORLD_LOCK_COND_AT 0xa8
#define GAME_WORLD_LOCK_STATE_AT 0xb0
#define GAME_WORLD_READ_LOCK 0x81211350ULL     /* the world's vtable +0x18: shared lock */
#define GAME_WORLD_READ_UNLOCK 0x81213110ULL   /* +0x20: its unlock */
#define GAME_WORLD_READ_LOCK_SLOT 0x18
#define GAME_WORLD_READ_UNLOCK_SLOT 0x20
#define GAME_RAY_EXECUTE 0x80e86730ULL         /* the synchronous query's executor (query): 1 when it hit */
#define GAME_RAY_QUERY_VTABLE 0x8499fba0ULL    /* the ray query's class (f_80e865e0's) */
#define GAME_FILTER_VTABLE_SLOT 0x84cd7580ULL  /* the collision filter's class: its pointer here, +0x10 */
#define GAME_RAY_QUERY_SIZE 0x180
#define GAME_BODY_HANDLE_AT 0x78               /* a rigid body's +0x78 -> +8: its handle, the query's +0x120 (f_8121dd00) */
#define GAME_BODY_GROUP_AT 0x150               /* its +0x150 -> +0xc: its collision group, +9 & 0xf0 its flag (f_803f2dd0) */

/* The entity layers (bits of the filter's +0x138), grouped as the API's kinds */
#define GAME_LAYERS_OBJECT 0x7ULL              /* Object, SmallObject, GroundObject */
#define GAME_LAYERS_PLAYER (1ULL << 3)
#define GAME_LAYERS_CHARACTER (1ULL << 4)
#define GAME_LAYERS_WATER (1ULL << 5)
#define GAME_LAYERS_GROUND 0x2803c0ULL         /* GroundHighRes (+Smooth, +Rough), GroundStaticTree, and 19 and 21: the
                                                  rest of the scenery preset 26 the game's checks use most */
#define GAME_SUBLAYERS_DEFAULT 0x07ffffffeeffffffULL   /* the game's rays' sub-layer mask */

enum {   /* GameRayHit.kind, the API's RayKind's order */
    GAME_RAY_GROUND, GAME_RAY_OBJECT, GAME_RAY_CHARACTER, GAME_RAY_PLAYER, GAME_RAY_WATER, GAME_RAY_KINDS
};
#define GAME_RAY_ALL_KINDS ((1u << GAME_RAY_KINDS) - 1)

typedef struct {
    float from[3], to[3];   /* metres */
    unsigned kinds;         /* 1 << GAME_RAY_*: what it hits */
    uint64_t ignore;        /* an actor's address: its bodies' collision group is passed through (0: none) */
    uint64_t frame;         /* the game frame (the busy wait's budget is a frame's) */
} GameRayRequest;

typedef struct {
    int hit;           /* 1 when it hit before its end */
    float position[3]; /* where (the end on a miss) */
    float normal[3];   /* the surface's, unit length (0s on a miss) */
    float distance;    /* metres from the start to position */
    int kind;          /* GAME_RAY_*, -1 on a miss */
    int inside;        /* it started inside what it hit (distance 0) */
    uint64_t body;     /* the hit body's handle (0 on a miss) */
    uint32_t actor_id, actor_generation;   /* the listed actor (host/game/actors.h) whose body it is; 0: none */
} GameRayHit;

#define GAME_RAY_ALL_MAX 16   /* rayAll's hits */

/* 1 when this build has the game's ray query (its build, and every function above in the lift) and HOS_WORLD_RAY is
   not 0 */
int game_world_ray_ready(void);

/* Casts the ray on the calling guest thread (the main thread at the acquire phase: the mods'): the nearest hit, or with
   all, up to max hits along it, nearest first, each body once. find_actor: name the listed actor of a hit (the list is
   the one game_actors_poll keeps).
   Returns the hits (0: a miss), -1: no world to ask (the title screen, a load) or its lock busy past the wait, -2: not
   here (not a guest thread, or this build has no ray). */
int game_world_cast(const GameRayRequest *r, GameRayHit *out, int max, int find_actor);

/* What the rays have done since the start (the log's and the tests'): casts, busy at the first try, slept on, given up */
void game_world_ray_stats(uint64_t *casts, uint64_t *busy_tries, uint64_t *slept, uint64_t *busy_given_up);

#endif
