# The world: a ray against the game's collision

`longshot/world`'s `ray(from, to)` (the Modding API spec's `longshot/world`) asks the game's own collision where a ray
first hits. This page is for contributors and says where that stands. Mod authors read the
[reference](../../../assets/modding/docs/reference.md). The code is `host/modapi/world.c` (the API) and `host/modapi/services_game.c`
(its feature).

**Not built yet on any game build.** `has("world.ray")` is false, and a call throws `NotAvailableError` naming
`world.ray`, from the bindings' feature check. The export is there on every build, so a mod written against it loads
everywhere and starts working on the first build that answers. The fake game (`@longshot/mod-tools`) matches the game:
`world.ray` is absent until a test gives it a world to cast against (`game.allowRay(cast)`). That test's
`cast(from, to)` returns the first hit as `{ position, normal }`, `null` for a miss (read as the game's miss: the ray's
end, no normal, the whole length), or `undefined` for no world to ask (the call then returns `null`).

## What was found in the game

A read of the lifted code (no run) found the game's own synchronous collision query. It is a small executor that takes a
ray query object: start and end, a collision filter with the layers the ray hits, and outputs for the hit, the position,
the normal, the fraction and the distance. The executor finds the physics manager's world, takes that world's lock, runs
the query (which reaches Havok's `hknpWorld::castRay`), and releases the lock. The game calls it from more than 40
places, among them its AI's ray queries, which run on job workers. The host would build the query on the main thread's
guest stack and call the executor with `game_call` (`host/game/game.h`) at the acquire phase, as `host/game/items.c`
calls the game's pouch.

## The lock, read from the code (2026-11-20)

A second read (no run) settled what the lock is, and showed it is **not provably safe** at the acquire phase:

- **What it is** (high): the game's own reader/writer lock on the world, not an nn::os one: a mutex at world `+0x88`, a
  condition variable at `+0xa8`, a 64-bit state at `+0xb0` (bits 16 and up the writer thread with a recursion count,
  the low bits the readers). The executor (`f_80e86730`) takes it **shared**: a reader waits only while a writer holds
  it, never on other readers. (World vt `+0x18`/`+0x20`, `f_81211350`/`f_81213110`; the exclusive lock vt `+0x28`/`+0x30`.)
- **Who writes** (high for these): the **physics step** holds it exclusively for the whole step (the manager's
  vt `+0x20`/`+0x28`, `f_838cffb0`/`f_838d0080`, around `hknpWorld::stepCollide` and `stepSolve`, whose tasks run on
  Havok's thread pool); and body operations (`f_804f1f70`, `f_807fd9e0`, `f_80979260`, `f_80979600`, `f_838cd010`,
  `f_803b6970`: likely adds, removes and transforms from the actor create/delete threads, which run through the
  acquire phase).
- **The gap**: which thread runs the step, and that it never waits on the main thread while holding the lock, were not
  traced (the step is reached through a virtual call on an object not followed). If any writer waits on the main thread
  while it holds the lock, a ray at the acquire phase deadlocks the game; if none does, a ray can still stall for up to
  a whole physics step. So `has("world.ray")` stays false.
- **Thread context** (medium-high): no worker id is needed: the lock caches the thread through the game's TLS slot or
  asks nn::os, and `castRay`'s path makes its per-thread Havok context on first use (under its own mutex).
- **A way that never blocks** (not checked against the code): a try-read (`TryLockMutex` on `+0x88`, and only with no
  writer in the state word add a reader), else answer "no world" that frame. Its interplay with the writer's
  compare-and-swap loop needs its own review before it is wired.

The query, if a run shows it safe: the 0x180-byte object `f_80e865e0` builds on its stack (vtable `0x8499fb90 + 0x10`;
start at `+0x08`, end at `+0x14`; the filter at `+0x128`, its hit mask at `+0x138` from the preset table
`[[[0x84c9df00]]+0x18]+0x48`, bits 14 and 15 cleared; outputs: hit `+0x20`, position `+0x24`, normal `+0x30`, fraction
`+0x3c`, distance `+0x40`). The scenery preset: `QueryPhysicsRayCastDistanceToGround` uses 48 (33 with its Bool), the
"ground under a point" check `f_80e865e0` uses 50 with the ray's layer 3; 48 is the best guess, for a run to confirm.

## What a build needs before `has("world.ray")` says true

1. **The lock.** The executor takes the physics world's lock. Whether the main thread may take it at the acquire phase
   has not been shown: the physics step on another thread may hold it while it waits on the main thread, which would
   hang the game. The acquire phase's own open question is the same (`host/game/phases.h`). A run has to call the query
   there many times, in play, across area loads, and never stall.
2. **The layers.** The filter's hit mask comes from a table of presets the game's own callers pick from. Which preset
   means "the scenery Link stands on and bumps into", as opposed to actors, water or trigger volumes, has to be checked
   in the game: a ray straight down from Link's head hits the floor at his feet, one through a wall stops at the wall,
   one through an enemy does not stop at it.
3. **The addresses.** The executor, the query's and the filter's vtables, and the manager's singleton are this build's
   only. They go in the build's site table with the others, checked before use (`game_has`). A build without them
   keeps `world.ray` absent.

Until all three hold, `services_game.c` answers false for `world` and `world.ray`. `world.c`'s own answer, which only a
test's stand-in game reaches, is `null`.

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
