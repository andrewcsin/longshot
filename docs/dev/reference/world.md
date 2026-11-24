# The world: rays and shapes against the game's collision

`longshot/world`'s `ray(from, to, options?)` and `rayAll(from, to, options?)` ask the game's own collision what a ray
meets: where, what kind of thing (`RayKind`), and which actor. Its shape casts and overlaps (`sphereCast`,
`capsuleCast`, `boxCast`, each one's `All`, `overlapSphere`, `overlapCapsule`, `overlapBox`) ask the same of a sphere, an
upright capsule or a box swept from one place to another, or put at one ([Shapes](#shapes)). This page is for contributors and says how they are built
and what was found in the game. Mod authors read the [reference](../../../assets/modding/docs/reference.md). The code
is `host/game/world.c` and `world.h` (the game's query, its lock, the layers, the actors), `host/modapi/world.c` (the
API) and `host/modapi/services_game.c` (the features).

**In the game build it was read in** (main `e0f3ccfa`): `has("world.ray")` and `has("world.rayAll")` are true there
and false on any other build (`game_world_ray_ready`: the build id, and the executor and the lock's two functions in
the lift; the shapes' `has()` also needs the shape query's functions, `game_world_shape_ready`), so a mod written against them loads everywhere and works where the game answers. `HOS_WORLD_RAY=0` turns
both off (a kill switch). The fake game (`@longshot/mod-tools`) keeps them absent until a test gives it a world to cast
against (`game.allowRay(cast)`); the test's `cast(from, to, options)` gives what lies along the ray (one hit or a list,
each with a `kind` and an `actorKey`), and the fake filters it by the call's options as the game does. The shapes
likewise, with `game.allowShapes(cast)`: `cast(query, options)`, the query its shape, sizes, places and `overlap`.

## What a mod gets

The same shape as other engines' rays (Unity's `Physics.Raycast`/`RaycastAll`, Unreal's line traces, Godot's
`intersect_ray`, Roblox's `workspace:Raycast`):

- **What it hits**, by kind: `ground`, `objects`, `characters` and `water` unless turned off; `player` (Link) only when
  turned on, so a ray cast from Link does not stop on him at distance 0 (as Unity skips the collider a ray starts in).
- **An actor to pass through** (`ignore`, an actor's key): the ray skips its bodies, as through the actor it is cast
  from (Unreal's ignored actor, Godot's `exclude`, Minecraft's casting entity).
- **What it hit**: position, normal, distance, its `kind`, the `actorKey` of the actor whose body it is (for a mod that
  reads the actors: `actors.list({ key })`), and `inside` when the ray started in it.
- **Every hit along it** (`rayAll`): nearest first, each body once, at most 16.

The shapes ([below](#shapes)) are the same with a thickness: Unity's `SphereCast`, `CapsuleCast`, `BoxCast`, their
`All`s and `OverlapSphere`/`Capsule`/`Box`, Unreal's sweeps and overlaps, Godot's `cast_motion` and `intersect_shape`.

## How a cast runs

On the calling thread, the main thread at the acquire phase (the mods' serial point), in `host/game/world.c`:

1. **The world**: the game's runtime object (its pointer at `0x84ea7ff0`), its physics manager at `+0xc0`, the
   manager's world 0 at `+0xc8` (its own getter, `f_838d01d0`, is that load), its vtable checked to hold the lock's
   two functions. No runtime, manager or world (the title screen's first frames, a load): `null`.
2. **The lock**, taken without a wait that could hang ([below](#the-lock)).
3. **The query**, built below the caller's guest stack as the game builds its own. The game has no constructor for it:
   each of its about 60 ray casts builds the 0x180-byte object inline (`f_80e865e0`, the "ground under a point"
   check, among them), and the host does the same: vtable `0x8499fba0`; start `+0x08`, end `+0x14` (metres); a
   collision filter at `+0x128` (vtable `[0x84cd7580] + 0x10`; the ray's own layer at `+0x130`, 3, the player's, as the
   game's checks; the collision group it passes through at `+0x134`, with bit 12 of `+0x130`; the entity layers it
   hits at `+0x138`; the sub-layers at `+0x140`, the game's own mask).
4. **The executor**, `f_80e86730(query)`, with `game_call`: it takes the lock shared again (nested: the game's fast
   path, which never waits while a reader holds it), runs Havok's `hknpWorld::castRay` (the closest hit), and lets
   that hold go.
5. **The hold let go** by the game's own unlock (`f_81213110`, the world's vtable `+0x20`).
6. **The outputs**: the hit byte `+0x20`, the position `+0x24`, the normal `+0x30`, the hit body's handle `+0x120`
   (-1 before a hit). The distance is the host's, from the ray's start.
7. **Its kind**: the same ray again against one kind's layers at a time, the ground first (the commonest), until the
   same body (by handle) is hit; the last kind asked needs no cast. A ground hit costs one more cast.
8. **Its actor**: the listed actor (`host/game/actors.h`) one of whose bodies has the hit's handle. A rigid body's
   handle is `[[body + 0x78] + 8]` (what `f_8121dd00` gives the query); an actor's bodies are its main rigid body
   (`game_actor_body`), its character controller's own (`+0x20`), and the body its controller drives (`controller
   +0x10 -> +0x108`: Link's, found in a run by its handle). An object of several bodies may be hit on one of the
   others (a run met one in Link's house): its kind is right, its actor null.
9. **`ignore`**: the actor's collision group, as the game's own helper reads it from a body (`f_803f2dd0`: the body's
   `+0x150 -> +0xc`, its flag `+9 & 0xf0`) and puts it in a ray's filter (`f_80e86ac0`). A group's bodies do not meet.
10. **`rayAll`**: the ray cast on from 1 cm past each hit; a body hit again at once (the ray started inside it, a
    convex body's far side) is stepped through 10 cm at a time, so each body is one hit.

The core is taken for the whole of it (`hos_vcore_back`), as the game's own code would hold one: nn::os's HLE has
checkpoints, and the executor is lifted code.

## Shapes

The game has its own shape query: its AI's `QueryPhysicsCastShapeEntitySphere` (`f_82ac68d0`) and about 90 other
places build one on their stack, as the ray's callers do, so the host builds it the same way (`shape_query` in
`host/game/world.c`, the offsets in `world.h`):

1. **The query**: a 0x12d0-byte object below the caller's guest stack, constructed by the game (`f_80a65640`: the
   object, no shape yet, the mode, its own layer 3, the player's, as the ray's), then given its shape's class: a
   vtable for each shape (the game's own: `[0x84c9f290]`, `[0x84c9eac0]`, `[0x84c9f4e8]`, each `+0x10`), each with
   its destructor at `+0x58` (checked against the build's).
2. **The shape**, built in place at `+0xec0` by the game's builder for it, which leaves it at `+0xec8` for the query's
   `+0x08`: a sphere of a radius (`f_803bd550`, the radius in `s0`: `game_call_more` gives float arguments), a capsule
   between two points (`f_80d1eba0`: the host's are its caps' centres, straight up and down from the centre), a box of
   half extents about a centre (`f_8047e6f0`). Each makes a Havok convex shape in the query's own 0x400-byte arena:
   nothing on the heap. (The game's `hknpSphereShape` and `hknpCapsuleShape` classes are only its serialised ones'
   reflection: their vtables are written by the reflection's constructors alone.)
3. **The sweep**: the centre's start at `+0x10`, its end at `+0x1c`, the rotation (a 3x3 at `+0x28`, the
   constructor's identity: the shapes stay upright, the box along the world's axes), the same collision filter as the
   ray's at `+0x120` (its own layer `+0x128`, the group passed through `+0x12c`, the entity layers `+0x130`), and the
   groups passed through as the game's `f_8387ad90` adds one (a list at `+0x8c`, its count at `+0x10c`). The flags at
   `+0x110` are the game's sphere query's (`0xc`); an overlap adds bit 7 and puts the end at the start: the query then
   asks Havok's closest points within `+0x11c` (0) in place of a sweep.
4. **The run**: `f_805efbc0(query)`, under the lock taken as for a ray. It calls the class's `+0x48`, `f_804ea3e0`,
   which takes the world's lock shared inline (the same protocol: nested, the fast path) and calls Havok's
   `hknpWorld::castShape` (the world's vtable `+0x450`) or its closest points (`+0x460`). The mode at `+0x118`: 0 the
   nearest hit (the casts), 2 every hit (the `All`s and the overlaps).
5. **The hits**: the collector at `+0x70` (`+0x180`), its count at `+8` and its entries at `+0x28` (16 bytes: a
   contact and a flag byte). A contact: the point at `+0` (on what was hit, with the flag's bit 0, set in every run's
   contact), the normal at `+0x18`, the sweep's fraction at `+0x50` and the distance the shape went at `+0x54` (an
   overlap's: 0 and its depth), the hit rigid body at `+0x68` (`+0x60` without bit 0: `f_805fd650`). A mesh gives a
   contact a triangle: the host keeps each body's nearest, and one for an actor's several bodies (their shared
   collision group: Link's two). The game's own reader skips a contact with bit 1 of the flag or bit 2 of its `+0x5c`,
   and the host does too.
6. **Its kind** is the hit body's own layer, with no second query (a ray's needs one, as its query gives a handle, not
   the body): the body's filter word (`+0x150 -> +8`, the layer in bits 0 to 5, as the game's own `f_83234700` reads
   the sub-layer in 6 to 11). Its actor as a ray's, by the body's handle.
7. **Let go**: the class's destructor (the shape's too).

A sweep that touches something where it starts gives distance 0 and `inside`. A sweep with no length is no overlap
(it gives a miss in the air, as the runs showed): the overlaps are their own calls.

## The layers

The filter's entity layers are a bit each. Their names are in the binary in this order (Object, SmallObject,
GroundObject, Player, Character, Water, GroundHighRes, GroundHighResSmooth, GroundHighResRough, GroundStaticTree,
HitOnlyGround, CharacterSight, CameraSight, CameraBody, NoHit, CustomReceiver, ...; 22 in all), and a run checked them
by casting the same rays with one bit at a time against things of each kind:

| Bit | Layer | Met there | Kind |
|---|---|---|---|
| 0-2 | Object, SmallObject, GroundObject | Kokiri Forest's doors, each named by its actor | `object` |
| 3 | Player | Link (from above: the top of his head; from inside: at once) | `player` |
| 4 | Character | Keese and Octoroks spawned at Link, a Kokiri by the forest's exit | `character` |
| 5 | Water | Lake Hylia's surface (flat at y 130.78 and 141.03), the stream under Kokiri Forest's dragonflies | `water` |
| 6-9, 19, 21 | GroundHighRes (+Smooth, +Rough), GroundStaticTree, ... | terrain, floors, walls, roofs, beds, lamps, trees | `ground` |
| 11-15 | the sight and camera layers, NoHit, CustomReceiver | never asked (the game clears 14 and 15 from its own rays) | |

The squirrels, insects and Navi have no collision body: no ray meets them, the game's own neither. The game's ray
checks mostly ask preset 26 of its preset table (`[[runtime +0x18] +0x48]`): the ground bits and GroundObject, not
characters, Link or water; preset 48 is every bit.

**The invisible walls answer no ray.** Their bodies are GroundHighRes of the sub-layer AirWall
(`FldObj_AirWall_Base_Body_0`; the player's wall `HitOnlyPlayer`), but a run cast across the Kokiri Forest's
(`FldObj_AirWall_Player_GenerateNavMesh`, found by their placements) with every entity layer, every sub-layer, every
layer of the ray's own, in both of the physics manager's worlds (world 1, which no game ray query asks, met the same
as world 0), and met only terrain and a Kokiri. They are its character controllers' collision, not the ray queries'.
A mod that needs them would intersect the walls' own shapes, from the map's placements and their `ShapeParam`: a
later change.

## The lock

Read from the code (build `e0f3ccfa`) and run. The world's lock is the game's own reader/writer lock, not an nn::os
one: a mutex at world `+0x88`, a condition variable at `+0xa8` and a 64-bit state at `+0xb0`:

- **The state**: 0 when free. With readers, `0x10000` and a count: 1 a reader for a thread of priority 16 or less (the
  priority the lock reads from the game's thread record, through the TLS slot at runtime `+0x38`, else nn::os's),
  `0x400` one above 16. With a writer, its thread (`nn::os::ThreadType*`, 48 bits) in bits 16 and up and a recursion
  count below.
- **A writer** (`f_800ffea0`, the vtable's `+0x28`; inlined in the physics step `f_838d0080`) takes the mutex, waits on
  the condition variable while anyone reads, sets its thread, and **holds the mutex until its unlock**. Writers: the
  physics step and a body's add, move or removal.
- **A reader** (`f_81211350`): a thread of priority 16 or less adds itself by a compare-and-swap, with no mutex, while
  others already read; from 0 it takes the mutex, waits while a writer holds the lock, adds itself, signals and lets
  the mutex go. A thread above 16 holds the mutex while it reads. The unlock (`f_81213110`) takes a reader away the same
  way, the last one under the mutex.

The game has no try-lock for it, and whether a writer can wait for the main thread while it holds it was not traced,
so the main thread must never wait for it unbounded. `try_read` takes the same hold the game's reader would: a
compare-and-swap while others read, or from 0 under `nn::os::TryLockMutex` (the host's HLE, `host/nn_os_sync.c`, called
directly as `host/nn_syncpt.c` calls its own); a writer in the state, or the mutex held, is busy. Held so, the
executor's nested shared lock takes the fast path, and the game's own unlock lets the hold go (it can wait on the
mutex only for a writer between its lock and its condition variable wait, or a reader above 16 casting: short, and
neither waits for the main thread). The main thread reads as priority 16.

**Busy**: tried again for 50 microseconds (the runs' writers let go in 2 to 81), then once a frame slept on for 1 ms
with the core given up (`hos_sleep_ns`: no CPU, and a mod's callback budget is CPU time), then `null` for the rest of
that frame. An earlier version spun 2 ms instead, and one cast spent most of a callback's 5 ms: the mod was faulted.

## What the runs showed (2026-11-22 and 23)

Probe mods through `dev.py game-tests` (the save `kokiri-start`; Windows, an RTX 4060 laptop GPU), with `HOS_RAY_TRACE=1`:
Link's house, Kokiri Forest, Hyrule Field and Lake Hylia, across map changes and through the loads.

- **No stall, no crash** in more than 100,000 casts, 4 to 16 a frame on top of the probes.
- **The cost**: about 60 microseconds a cast; a `ray` with its kind, about 100 microseconds (two casts, one for the
  kind); the slowest, a cast that slept on a busy lock, about 3 ms.
- **The lock**: busy at the first try 15 times in 8,400 requests, slept on 4 times, given up once (one `null`).
- **The checks** (the run's own PASS lines): the ground under Link at his feet; Link not hit by default, hit with
  `player: true` and named by his key, passed through with `ignore` his key, `inside` from within him; a Keese spawned
  in front of him hit as a `character` with its key, passed with `characters: false`, and `rayAll` down through it
  giving it, then the ground; a door an `object` with its key; at Lake Hylia, 18 of 18 rays stopping on the water's
  surface as `water`, and with `water: false` on the bed below.

**The shapes** (2026-11-23, two runs of a probe in Link's house in Kokiri Forest, then 20 sphere casts a frame for 30
frames): 26 checks of 26 passed. A sphere of 0.3 m swept down onto the floor stops with its centre 0.30 m above it,
the normal straight up; a capsule of 0.35 m and 1.8 m, 0.90 m above; a box of half height 0.2 m, 0.20 m above. With
`player: true` Link is hit first, once (his two bodies), named by his key, and passed through with `ignore`; the `All`s
give Link, the floor and the ground under the house, each at its own distance, nearest first. An overlap at his feet
touches the floor, one at his chest only Link (with `player: true`), one in the air nothing; a capsule where he stands
nothing, sunk 0.3 m the floor. A Keese spawned in front of him: a sphere onto it a `character` with its key, an overlap
on it the same, passed with `characters: false`. Swept out in eight directions at chest height, a sphere of 0.4 m always
stopped short of a ray along the same line. **The cost**: about 140 microseconds a shape on average (20 a frame took
about 3 ms of the mod's frame, which the runtime warns about past 2 ms); the first ones of a run, and a few later
boxes, 1 to 8 ms. No busy lock in the runs.

## Switches

- `HOS_WORLD_RAY=0`: no rays and no shapes (`has("world.ray")`, `has("world.sphereCast")` and the rest false), a
  kill switch.
- `HOS_RAY_TRACE=1`: the first 40 rays logged (the ray, its kinds, the ignored actor's group, the hits), busy waits,
  and every 600 requests, rays and shapes together, the counts (requests, casts, their average and slowest time,
  busy, slept, given up).

## The world's state

`world.states`, `state` and `setState` (host/modapi/worldstate.c; the fake game's table, lib/services.js WORLD_STATES,
is checked equal by tests/test_mod_world_state.py) name parts of the story state by the game's own saved switches. How
they were found (a developer's PC, the game's data and code read for understanding; names only here): placements gate
on a `Presence` flag, story progress is `Step_<quest>` enums with BoolExp helpers, and the switches below are what the
level logic and the event flows set.

- `openForest`: the forest exit's air wall (`FldObj_AirWall_Player_GenerateNavMesh` in KokiriForest_Child) is present
  while `KokiriForest_Npc_Kokiri_007_Child_Blocker_00` is on (its default); the level logic clears it (and `_Blocker`)
  when the Kokiri Emerald's quest completes. Medium: the logic may set them back.
- `openDoorOfTime`: the Market's logic opens the Temple of Time's door when `Market_Child_TimeTempleDoor_Opened` is on
  (or the DoorOfTime quest is past its sixth step). The Master Sword and the age change are separate.
- `kakarikoGate`: `Npc_Hylia_Soldier_003_GateOpen`, set by the guard's flow when shown Zelda's letter; what physically
  blocks the gate was not traced.
- `gerudoCard`: `IsGet.Item_Token_Gerudo`; the fortress's sneak logic sends Link to prison while it is off. The pouch
  content itself is not given by this.
- `trial*`, `trialsCleared`, `ganonCastleGate`: `InsideGanonCastle_Dungeon_BarrierRemove_<trial>` (with
  `HavePlayedEvent.` twins the sages' effects follow, not written), `InsideGanonCastle_IsAllBarrierClear` (the barrier
  actor is deleted on it), `GanonCastle_IsOpenMainGate`.
- `ganonBossKey`: the tower door asks QueryDungeonIsGetBossKey (f_82a0bd70) in InsideGanonCastle, which reads
  `DungeonInfo.InsideGanonCastle.IsGetBossKey`.

What a game run has to confirm, for each: set at a new game's first frame in play, the state shows (the wall gone, the
door open, the guard moved, the barrier down), holds across a map change and a save and load, and the level logic does
not write it back.
