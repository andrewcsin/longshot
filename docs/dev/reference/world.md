# World

How the mods' world layer works inside the game: `longshot/world`'s rays, travel and story state, `player.setAge`, the
shapes and models `gfx.world` draws in the scene, and the actors' places those use. What a mod sees is in the modding
docs: [World drawing](../../modding/world.md) and [Writes](../../modding/writes.md).

| What | Where |
|---|---|
| `longshot/world` and `player.setAge`: rays, destinations and travel, the world's state | `game/crates/api/src/services/world.rs` |
| The rays' cast on the physics step, and the query's layout | `game/crates/game-core/src/rays.rs`, `game/crates/game-core/src/layout/rays.rs` |
| The map changes: teleports, the age switch, the destinations, their queue | `game/crates/game-core/src/travel.rs` |
| The shapes and models a mod draws, checked and capped | `game/crates/api/src/services/gfx.rs`, `game/crates/api/src/services/models.rs` |
| Their frame's list handed to the renderer (`game_world_draws`, `game_world_models`) | `game/crates/longshot-game/src/world.rs`, `game/game.h` |
| The actors' list, their places and attachments | `game/crates/api/src/services/actors.rs`, `game/crates/game-core/src/actors.rs`, `game/crates/game-core/src/attach.rs` |
| The checks | `cargo test -p api` (world, gfx, models), `cargo test -p game-core` (the layouts, the slots), `cargo test -p longshot-game`, `tests/test_gfx_world.py` |

## Rays

`world.ray(from, to, options?)` and `world.rayAll(from, to, options?)` cast a ray against the game's own collision and
settle a Promise with its nearest hit, or every hit along it (nearest first, each body once, at most 16), or null. A
hit has `position`, `normal`, `distance`, its `kind` (`RayKind`: ground, object, character, player, water), the
`actorKey` of the actor whose body it is (for a mod with `actors.read`), and `inside` (the ray started in it). A
[colliding camera rig](camera.md#colliding) casts the same rays, against the ground alone.

The same shape as other engines' rays (Unity's `Physics.Raycast`/`RaycastAll`, Unreal's line traces, Godot's
`intersect_ray`): the kinds are on or off (`RayOptions`: the ground, objects, characters and water on, Link off so a
ray cast from him does not stop on him at once), and one actor's bodies are passed through (`ignore`, its key: the
actor the ray is cast from).

### Where it is cast

Not on the main thread. The game's query executor (`rays.execute`) takes the physics world's reader/writer lock
shared, and the physics step holds it exclusively for its whole step while it waits on job batches, which may run on
the main thread: a cast from there could wait on a step that waits on it. So the step casts: the site
`physics.stepped` is at the end of the step play runs (the manager's end of a step, as it releases the world's lock),
and `physics.steppedOther` after the manager's other, whole step, with the world stepped and the lock still the
stepping thread's (its read side lets its own writer in). (`physics.stepped` was first placed after a whole step, as
`physics.steppedOther` is; a listener there heard nothing in a minute of play, and that step's code is cold in the
shipped profile, as the other's is.)

The hand-over is a fixed array of 256 slots (`game_core::rays::RAYS`). The main thread writes a slot's ask and marks
it asked (a release store); the step takes each asked slot with a compare-and-swap, casts, writes the answer and marks
it done; the main thread reads a done answer (an acquire load) and frees the slot. A slot's ask and answer sit behind
a lock each that the state's owner alone takes, so it is never contended. A ray not answered within 4 frames
(`RAY_FRAMES`) is cancelled and settles null: an asked slot is freed at once, a casting one is marked dropped for the
step to free. A stopped mod's rays are let go (`world_gone`). With no ray asked the sites are off, and a step costs its
flag's load. A mod may ask 64 rays a frame, `ray` and `rayAll` together.

### The query

The query object is built as the game's own ground check (f_80e865e0) builds it on its stack: 0x180 bytes, its
vtable, the ray's start and end, a collision filter, and outputs for the hit, position, normal, fraction, distance and
the hit body's handle (`+0x120`, all ones before a hit) (`layout/rays.rs`). The filter is set from the game's preset 48
(every layer), then given the entity layers of the kinds asked (its first mask word at `+0x138`, bits 14 and 15
cleared as the game's own rays clear them; the game's sub-layers at `+0x140`), the ray's own layer at `+0x130` (3, as
the ground check), and an actor's collision group to pass through (`ignore`: at `+0x134`, with bit 12 of `+0x130`
when the group is flagged, and in the query at `+0x94` and `+0x98`, as the game's own helper f_80e86ac0 puts it).

**Preset 48 is every layer, Link included.** A run with the preset alone (the first version of this, "the scenery")
stopped a ray down through Link on the top of his head, 1.17 m above his feet. The kinds below fix that: a ray asks
for its layers by kind, and the camera's for the ground alone.

### The kinds

The filter's entity layers are a bit each. Their names are in the binary in this order (Object, SmallObject,
GroundObject, Player, Character, Water, GroundHighRes, GroundHighResSmooth, GroundHighResRough, GroundStaticTree,
HitOnlyGround, CharacterSight, CameraSight, CameraBody, NoHit, CustomReceiver, ...; 22 in all), and a run of the C
mod API's rays (#2422) checked them by casting the same rays with one bit at a time against things of each kind:

| Bit | Layer | Met there | Kind |
|---|---|---|---|
| 0-2 | Object, SmallObject, GroundObject | Kokiri Forest's doors, each named by its actor | `object` |
| 3 | Player | Link (from above: the top of his head; from inside: at once) | `player` |
| 4 | Character | Keese and Octoroks spawned at Link, a Kokiri by the forest's exit | `character` |
| 5 | Water | Lake Hylia's surface, the stream under Kokiri Forest's dragonflies | `water` |
| 6-9, 19, 21 | GroundHighRes (+Smooth, +Rough), GroundStaticTree, ... | terrain, floors, walls, roofs, beds, lamps, trees | `ground` |
| 11-15 | the sight and camera layers, NoHit, CustomReceiver | never asked (the game clears 14 and 15 from its own rays) | |

A hit's kind is the ray cast again with one asked kind's layers at a time, the commonest first (ground, character,
object, water, Link), until the same body (by its handle) is hit; the last kind left needs no cast. A ray of one kind
costs one cast. `inside`: the hit is where the ray started.

### Every hit along a ray

`rayAll` is the game's own every-hit ray query: the same query, in the mode the game uses where it wants every hit
(f_83010540, which finds the water's surface and the ground under it, builds one on its stack). Its cast method reads
the query's mode at `+0x8c`: 0 is Havok's closest-hit collector (the ground check's, and `ray`'s), 1 Havok's all-hits
collector, whose hits f_804e9830 makes records of (the shape query's collector holds the same records) and adds to the
query's hit list at `+0x68`. So the step builds it as f_83010540 does (`raw_all`):

1. **The query**: 0xed0 bytes below the stepping thread's stack, made by the game's constructor (`rays.allInit`,
   f_83010ac0: the query, its own layer 3, 0, 0), which makes its hit list in the query's own buffer (f_803bc780: 128
   entries, its mode 1), puts it at `+0x68` and sets the every-hit mode. The list's vtable is checked against the
   build's (`rays.hitsVtable`) before anything is read or cleared.
2. **The ray and its filter**, as a plain query's (`aim`): the start and end, the preset of every layer, the asked
   kinds' layers, the ray's own layer, the group passed through.
3. **The cast**: `rays.execute`, the same executor as a plain ray's.
4. **The hits**: the list's count at `+8` and its 16-byte entries at `+0x28` (a record, a flag byte), as the game's
   reader walks them (it reads them so for any list mode but 2, and the constructor's is 1), skipping what it skips (a
   record's `+0x5c` bit 2, an entry's bit 1). A record's point (`+0`), normal (`+0x18`), fraction (`+0x50`) and rigid
   body (`+0x68`). Each body's nearest record is kept (a mesh gives one a triangle), and an actor's several bodies are
   one hit (their shared collision group: Link's two); the nearest 16, sorted nearest first.
5. **Its kind** is the hit body's own layer (its collision info's word at `+0x150 -> +8`, bits 0 to 5; the game's
   reader checks it for the water's, 5), with no second cast. Its actor as a ray's, by the body's handle.
6. **Let go**: the list's clear (`rays.hitsClear`, its vtable's `+0x10`), as the game's reader lets it go.

One cast a ray, whatever it passes through. (The first version of `rayAll` cast on from past each hit and stepped
through a body 10 cm at a time: it could miss a second body touching the first, give a body twice, and gave up after
5 m. The game had the every-hit query all along.)

The squirrels, insects and Navi have no collision body: no ray meets them, the game's own neither. **The invisible
walls answer no ray**: their collision is the character controllers', not the ray queries' (a run swept every layer
and sub-layer across Kokiri Forest's, in both of the physics manager's worlds).

### Which actor

On the main thread, when an answer that hit a body is settled for a mod with `actors.read`: the listed actor
(`game_core::actors`, the list `actors.list` reads) one of whose bodies has the hit's handle. A rigid body's handle is
`[[body + 0x78] + 8]` (what f_8121dd00 gives the query); an actor's bodies are its main rigid body, its character
controller's own (`+0x20`), and the body its controller drives (`controller +0x10 -> +0x108`: Link's, found in a run by
its handle). An object of several bodies may be hit on one of the others: its kind is right, its actor null.
`ignore`'s group is read the same way, from the actor's bodies (f_803f2dd0's: a body's `+0x150 -> +0xc`, its flag
`+9 & 0xf0`), as the actor is when the ray is asked.

### What the runs showed

A probe mod through `dev.py game-tests` (the save `kokiri-start`, in Link's house; Windows, an RTX 4060 laptop GPU,
2026-11-27), rays from 2 m above Link to 3 m below him, cast by the step a frame after they were asked:

- `physics.stepped` is reached in play and the rays are answered (60 of 60 in the first run, none null).
- The default kinds: the ground at his feet (`y` his own, 118.44), its normal up, `actorKey` null.
- `player: true`: the top of his head (1.17 m above his feet), `kind` `player`, his key; with `ignore` his key, the
  ground again; cast from his chest, him at once, `inside`.
- `ground: false`: a miss (nothing else below him there).
- `rayAll` (the game's every-hit query) with `player: true`: him once (he has two overlapping bodies) with his key,
  then the ground at his feet; with `ignore` his key, the ground alone.

A second probe through `dev.py game-tests` (from `kokiri-start` it takes Link to Kokiri Forest with `world.travel`,
then casts straight down through every listed actor, 2026-11-27): the withered Deku Babas met as `character` with
their own `actorKey`, by `ray` and `rayAll`; the grass met as `object` with its own key; the treasure chests and the
trees as `object` with no key (hit on a body their actor's list does not name, as above). A grid of water-only rays
met the stream; `rayAll` down through a spot of it under a ledge gave the ledge's two ground bodies, then the water.

At open water (the stream, 20 cm deep there) the default kinds met its surface as `water`, `water: false` the bed
0.20 m below it, and `rayAll` the surface, then the bed (two ground bodies).

The C mod API's run (#2422, the same layers) met characters (Keese, Octoroks, a Kokiri), objects (doors, by their
actors) and water (Lake Hylia's surface) too.

## Destinations and travel

`world.destinations()` lists the maps a mod may travel to; `world.travel(map)` and `player.setAge(age)` ask for a map
change. Both go into the host's one queue of map changes (`game_core::travel::ask_teleport`, `ask_age`), shared with the Debug
tab, the control bridge and the input movie: one at a time, a later ask replacing one not taken yet, the outcome kept by
its ticket. At most 8 asks wait at once, all mods together.

A map change in this game runs only through an event: an entrance actor asks for `Dm_SY_BancChangeGo` with
`NextBanc`, `NextStartPos` and `BootEventName`, the event calls GameSystemActor's ReserveBancChange, and the map loads
when the event ends. The teleport sends that same request at Link's next update, on the thread that updates him. A
request the game answers and then drops (nothing reserved, Link still there) is sent once more 1.5 s later.

The world step (each frame after `update`, before the Promises settle) settles each travel by its ticket: `{ done,
map, why }` once sent (with `why` when the event manager did not take it), not done when refused, replaced by a later
travel, or not taken within 1,800 frames (30 s at 60: Link was not in play). Link arrives at the map's first entrance.

## The world's state

`world.states()`, `world.state(name)` and `world.setState(name, value)` read and write parts of the game's story state
by Longshot's own names (`openForest`, `openDoorOfTime`, `kakarikoGate`, `gerudoCard`, `ganonCastleGate`, the six trials,
`trialsCleared`, `ganonBossKey`). Each name is a few of the game's saved switches, known by their names' hashes, and the
value each has when the part is on (`STATES` in `world.rs`; the fake game's copy is `WORLD_STATES` in the mod tools'
`lib/services.js`).

A state reads null with no save loaded, or when the game has one of its flags missing. `setState` writes only in play
and not during a load; it checks every flag exists first (a missing one is logged and nothing is written), then writes
each through the game's setter (`set_bool_queued`) and records each write in the mod's journal.
Not there yet: Zora's Fountain, the rainbow bridge and the carpenters ([Writes](../../modding/writes.md#the-worlds-state)
says why).

### What a game run must confirm

- Each state's flags are the ones named: `openForest` on lets Link out of the forest as a child with no sword or
  shield, `openDoorOfTime` opens the door, and so on.
- The game's level logic does not write a state back right after it is set mid-game (the modding docs advise setting
  them at a new playthrough's start).

## Shapes and models in the scene

`gfx.world` keeps each mod's shapes (lines, boxes, circles, billboards) and glTF models, checked and capped (2,000
shapes and 16,384 primitives a mod), and publishes the whole list at the frame's end when any changed or any follows an
actor. `longshot-game::world` lays it out as `game.h`'s `GameWorldList` and `GameWorldModelList` (a generation, a count
and the items, valid until the generation has changed twice); the renderer copies it at once into its own primitives and
draws them after the upscaler, before the game's HUD, tested against the scene's depth. The renderer's side, its checks
and what a run must confirm are in [World drawing](../../modding/world.md#for-contributors) and
[architecture: the world layer](architecture.md#the-world-layer).

## Actors' places

The world services take actors' places from game-core's actor list (`game_core::actors`), read on the main thread with bounded
reads; an actor's handle is its list (slot, generation), and a gone actor's handle is stale. A shape or model that
follows an actor is drawn at the actor's position each frame (a model turned with its facing too), and is not drawn
while the actor is not listed. A camera rig follows an actor the same way ([Camera](camera.md#an-override-and-its-rig)).
`actors.attach` binds an actor to another's bone with the game's own model bind, made at the child's own update
(`game_core::attach`).
