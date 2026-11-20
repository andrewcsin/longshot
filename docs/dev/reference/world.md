# The world: a ray against the game's collision

`longshot/world`'s `ray(from, to)` (the Modding API spec's `longshot/world`) asks the game's own collision where a ray
first hits. This page is for contributors and says where that stands. Mod authors read the
[reference](../../modding/reference.md). The code is `host/modapi/world.c` (the API) and `host/modapi/services_game.c`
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
