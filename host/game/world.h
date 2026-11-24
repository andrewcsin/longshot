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
    float center[3];   /* a shape's centre at the hit (its sweep's end on a miss); a ray's: position */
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

/* ---- Shapes: a sphere, a capsule or a box swept from one place to another, or put at one (an overlap) ----

   The game's own shape query (build e0f3ccfa, read from the code; its AI query QueryPhysicsCastShapeEntitySphere,
   f_82ac68d0, builds one on its stack as below): a 0x12d0-byte object, constructed by f_80a65640 (the object, 0, the
   mode, its own layer, its sub-layer, 1, 0), given its shape's class (a vtable per shape, each with its destructor at
   +0x58) and a shape built in place at +0xec0 by the game's builder for it, which leaves the shape at +0xec8 for the
   query's +0x08. Then the sweep's start at +0x10 and end at +0x1c (metres; the same place: an overlap), its rotation
   (a 3x3 at +0x28, identity from the constructor), the hits' mode at +0x118 (0 the nearest), and at +0x120 the same
   collision filter as the ray's (its own layer +0x128, a group to pass through +0x12c, the entity layers +0x130, the
   sub-layers +0x138); the groups it passes through, a list at +0x8c (8 bytes each, the count at +0x10c, the first
   the constructor's: f_8387ad90 adds one). f_805efbc0 runs it (vtable +0x48, f_804ea3e0: Havok's castShape, or with
   +0x110's bit 7 and no length its closest points, under the world's lock as the ray's executor takes it) and gives
   the hit byte (+0x64); the nearest hit's fraction of the sweep at +0x68 (the shape's centre then: f_8387b670). Every
   hit in the collector at +0x70 (+0x180): its count at +8, its entries at +0x28 (16 bytes: a contact and a flag byte);
   a contact's point at +0, its normal at +0x18, its fraction of the sweep at +0x50 and the distance the shape went at
   +0x54 (an overlap's: 0, and its depth, negative), the hit side by the flag's bit 0 (f_80aeb9e0; set in every run's
   contact: the point on what was hit); its rigid body at +0x60 or, with the flag's bit 0, +0x68 (f_805fd650); bit 1 of
   the flag or 4 of the contact's +0x5c, a hit the game's own reader skips (f_806cb6f0). A mesh gives a contact a
   triangle: the host keeps each body's nearest, and one for an actor's bodies (their shared collision group: Link's
   two). A hit body's own layer is its filter's word (+0x150 -> +8, bits 0 to 5, as f_83234700 reads its sub-layer):
   the hit's kind with no second query. */
#define GAME_SHAPE_QUERY_SIZE 0x12d0
#define GAME_SHAPE_QUERY_INIT 0x80a65640ULL    /* (query, shape, mode, own layer, sub-layer, 1, 0) */
#define GAME_SHAPE_EXECUTE 0x805efbc0ULL       /* (query): 1 when it hit */
#define GAME_SHAPE_SPHERE_BUILD 0x803bd550ULL  /* (holder; s0 the radius): centred on the query's position */
#define GAME_SHAPE_CAPSULE_BUILD 0x80d1eba0ULL /* (holder, &a, &b; s0 the radius): a and b its caps' centres */
#define GAME_SHAPE_BOX_BUILD 0x8047e6f0ULL     /* (holder, &half extents, &centre) */
#define GAME_SHAPE_SPHERE_CLASS_SLOT 0x84c9f290ULL    /* each shape's query class: its pointer here, +0x10 */
#define GAME_SHAPE_CAPSULE_CLASS_SLOT 0x84c9eac0ULL
#define GAME_SHAPE_BOX_CLASS_SLOT 0x84c9f4e8ULL
#define GAME_SHAPE_SPHERE_FREE 0x80a65ad0ULL   /* their destructors (the class's +0x58) */
#define GAME_SHAPE_CAPSULE_FREE 0x811269f0ULL
#define GAME_SHAPE_BOX_FREE 0x8271b1c0ULL
#define GAME_SHAPE_FREE_SLOT 0x58

enum { GAME_SHAPE_SPHERE, GAME_SHAPE_CAPSULE, GAME_SHAPE_BOX };

typedef struct {
    int shape;              /* GAME_SHAPE_* */
    float radius;           /* a sphere's, a capsule's */
    float half_height;      /* a capsule's: its centre to a cap's centre, along the world's up */
    float half[3];          /* a box's half extents, along the world's axes */
    float from[3], to[3];   /* its centre's sweep (metres); an overlap: at from */
    int overlap;            /* 1: what it touches at from, no sweep */
    unsigned kinds;
    uint64_t ignore;
    uint64_t frame;
} GameShapeRequest;

#define GAME_SHAPE_ALL_MAX 16

/* 1 when this build has the game's shape query (every function above) and HOS_WORLD_RAY is not 0 */
int game_world_shape_ready(void);

/* Sweeps the shape (or, overlap, puts it at from) on the calling guest thread: the nearest hit, or up to max hits,
   nearest first, each body once (an actor's several, once). A hit's position is the contact on what it hit, its distance how far the shape's
   centre went (0 for an overlap, and when it touched at the start: inside), center the shape's centre then.
   Returns as game_world_cast. */
int game_world_shape_cast(const GameShapeRequest *r, GameRayHit *out, int max, int find_actor);

#endif
