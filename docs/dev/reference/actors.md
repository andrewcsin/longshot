# Actors and damage: the game's side, and the services on it

How this game keeps its live actors, where it writes an actor's life when it is hit, what Longshot can see there, and
what the actor service and the damage rules built on that do. For contributors; mod authors want
[Actors](../../modding/actors.md) and [Rules](../../modding/rules.md). This is the research behind the Modding API plan's M7 pieces
for data rules and actors (the spec's 8.2, 9.3 and 18, the enemy editor), done as [items.md](items.md) was for items:
read from the game's code and lifted C on a PC that has the dump, and from Longshot's own code that already touches
actors (the Debug tab's Damage taken and heart protection, Link's update). **In the game, only the feature tests' first runs have run it** ([game tests](../game-tests.md)); of attaching and answers, one bind made and one answer taken (2026-11-20, [attaching](#attaching), [answers](#answers)), nothing more;
what a run has to confirm is listed [at the end](#what-a-game-run-has-to-confirm).

The code: `host/game/rules.c`, `host/game/actors.c`, `host/game/spawn.c`, `host/game/attach.c` and
`host/game/queries.c` (the game's side), `host/modapi/rules.c`, `host/modapi/actors.c`, `host/modapi/spawn.c` and
`host/modapi/attach.c` (the `longshot/rules` and `longshot/actors` modules), and their sites in
`game/<build>/sites.toml` ([below](#the-sites)).

## The answer, short

| Question | Answer | Confidence |
|---|---|---|
| Is there one place where an actor's life is lowered by a hit? | **Yes, for every GameActor**: the first compare-and-swap of `f_804bd8c0`, the life component's apply of the frame's hits. The Debug tab's Damage taken has scaled Link's hits there for years | High for Link (tested in the game by that feature); medium-high for the other actors (the code is GameActor's, shared; not run) |
| Is the hit's size there? | **Yes**: at that write `x9` is the hit, `max(raw, 0)` (`bic w9, w9, w9, asr #31` at `+0x3fc`); the game's new life is `min(life - hit, max)`, 0 when below | High (the Debug tab relies on it) |
| Is the hit actor's type there? | **Yes, by name**: the life component's resource record (`+0x10`) holds the name of its life parameters inline at `+0x58` (`Player` for Link, `Enemy_Octorok`, `Pot` for every pot): a kind's name, not the actor file's (`Obj_Pot_A_01`) | High for Link (Longshot's player check reads it); medium for the others' |
| Is the source (who hit) there? | **Its kind**: bit 0 of the life component's byte `+0x1370`, set from the hits registered this frame (`bfxil` at `+0xa54`, on the path that registers them, before the write). After the write the apply copies it to `+0x18b8` (`ldrb w8, [x21]; strb w8, [x21, #0x548]` at `+0x1188`, `x21` the component plus `0x1370`), the byte `QueryGetLastInternalDamageIsDamagedFromPlayer` reads: at the write `+0x18b8` still holds the last hit's. **Which actor hit was not found** (it is behind the "external damage calculator"'s last-attacker record, an actor link not resolved here) | Medium for `+0x1370` meaning "from Link" (read from the code, not run); none for the attacker's type |
| Damage type (sword, fire, bomb)? | A bitmask at `+0x1320` (`QueryGetLastDamageTypeFromExternalDamageCalculator` tests bit *n* of it), but the names of the bits are in the game's data, not read | Low; **not offered** |
| How does the game keep its live actors? | Every actor here is a **GameActor** (the class the game registers by that name, Link's too). Its list was not found; each frame the game calls GameActor's method `f_82c3d740` per actor, on its job threads | High for the class and the method's callers being GameActors; medium for "called once a frame for every live actor" |
| Type, position, health of an actor? | Type: the name of its life parameters (above); an actor with no life component, its actor file's name. Position: the floats at `+0x31c` (Link's are read there by `host/game/player.c`). Life and maximum: the life component's `+0x1c10` and `+0x1c18`, each a pointer to a parameter whose value is at `+8` (the event query `QueryActorLife` reads exactly these) | High for life (`QueryActorLife`); high for Link's position, medium for the others' |
| A creation serial, to tell a new actor at an old one's address? | **Not found** in GameActor's creator (`f_80ad3230`); the service uses the actor's components and life component, its type and its life instead (below) | — |
| Spawning? | **Yes, as co-op's #68 makes its bodies**: the general create `f_80392a70` asked from Link's update, the request followed and taken (`f_8038fbd0`) once made, cancelled while pending, the actor placed with `f_80c8fd60` and deleted with `f_800c6490` ([below](#spawning)); `actors.spawn` and `actors.remove` over `host/game/spawn.c`, under #68's gate | High for the calls and their order (proven by #68's two-game runs for its bodies); **seen once in the game** (a pot and an Octorok spawned by `tests/game-features/attach`, 2026-11-20) |
| A safe point to write an actor's life or position? | **Yes: the actor's own update.** The entry of GameActor's per-frame method (`f_82c3d740`, where `actors.update` records) runs on the thread about to update that actor, before the frame's hits; an inline rule there makes the writes the main thread queued ([below](#writes-to-actors)) | High that the place is the actor's own thread; medium for a life written there holding (read from the code, not run) |
| Moving an actor? | Through its **character controller's** own method (vtable `+0xe8`, `f_806d2530`): what `OneShotPhysicsCctChangePosition` calls, and the Debug tab's flight (tested in the game, for Link). An actor without one but with a main rigid body (a bomb, a pot): the body's transform setter `f_806d21c0` (`OneShotPhysicsRigidBodyChangePositionAndRotation`'s), given the whole 3x4 with the rotation the actor has | High for Link (the flight); medium for the other actors with a controller; medium for rigid bodies (the notes below saw it on screen on their build) |
| Its rotation, scale, velocity, ground, visibility? | Rotation: a 3x3 by rows at `+0x328`; scale `+0x34c`; velocity the main rigid body's `+0xe0`; ground and visibility from the controller and the model controller ([below](#the-actors-other-fields)) | Per field, below |
| Turning it, its velocity, hiding it? | The controller's rotation method (`+0x110`, `f_806d8910`, `OneShotCctChangeRotation`'s) and velocity method (`+0x78`, `f_80559cd0`, `ExecutePhysicsCctSetLinearVelocityMps`'s); for a rigid body its transform and velocity setters (`f_806d21c0`, `f_8014dbe0`); the model controller's shown byte as `OneShotSetModelVisible` sets it | Medium (read from the code; not run) |
| Lifting, carrying, throwing? | The **liftable** component (`components[+0x2c0]`): an active bit at `+0x28`, its state at `+0x2c`, the game's queries name the states; the thrown velocity at `+0x17c`. Read at the poll; its changes are the events | Medium-high ([below](#lifting-and-throwing)) |
| A bomb lit, its fuse? | **Lit through its own behaviour**: the site `actors.lights` answers its tree's query `QueryShootableGetState` (`f_82b03400`) with 2 for a few frames, and the tree lights the fuse ([below](#bombs)). The fuse's time left: **not found** | Medium-high for the site (read from the code; the notes saw the answer light a fuse on screen, on their build); none for a fuse read |
| Each hit, as an event? | **Yes**: `actors.damaged`, noted where the damage rules apply (`rules.lifeHit`) while a mod listens, told at the next acquire phase ([below](#each-hit-actorsdamaged)) | High for where (the rules' site); medium for one note per hit (a failed compare-and-swap's second pass is folded) |
| An actor's life at spawn? | **Yes**: `f_808f8c50` sets a life component's maximum and life from its data at the actor's creation and at its reset; the sites `rules.lifeInitMax` and `rules.lifeInit` are inline rules there ([below](#an-actors-life-at-spawn)) | High for the function (read plainly); medium that every actor's life is set only there |
| Link moved? | **Yes**: `player.setPosition` queues a write by Link's address, made by `actors.write` through his controller's `ChangePosition` (`f_806d2530`), the method the Debug tab's flight calls every frame ([below](#links-position-playersetposition)) | High (the flight's call, and the notes "confirmed on screen"); the site's entry rather than his movement update is a run's to confirm |
| Attaching one actor to another's bone? | **Yes, with the game's own model bind**: the request its action `OneShotModelBindSetModelBind` (`f_829108c0`) builds, handed to `f_808b01e0` from the child's own update (the site `actors.bind`); cleared with `f_80980340` ([below](#attaching)) | Medium-high for the request (every field read in the action and the bind); none run |
| A physics joint between two actors? | **Not offered**: the Liftable's fixed joint (`f_80c07c00`, `f_8097bc40`, `f_8097c260`, `f_8019fb50`, `f_8097c610`) was read, but the heap a mod's constraint would live in and what the world does with a constraint whose body is deleted were not ([below](#attaching)) | — |
| Answering a behaviour tree's question? | **Yes, for three queries**: `QueryDeathIsDead`, `QueryLiftableIsThrownState`, `QueryLiftableIsPutState`, each at its store of its answer (the sites `actors.answers.*`), from a table the mods' functions filled at the serial point ([below](#answers)) | Medium-high for the stores (each function read); none run |

## How it was found

As for items ([items.md](items.md#how-it-was-found)): the game's event actions and queries name themselves (each class
has a method returning its name; its `Execute` sits 20 slots after that method in the same vtable), its play reports and
debug texts name what functions do, and the call graph (`bl` targets) and the data that points at functions do the rest.
`capstone` over `work/sa/image/image.bin` and the lifted C in `work/sa/gen`, on the PC with the dump; nothing of it is
in the repository beyond function names, offsets and the masked words of each site's signature.

### The damage path: `f_804bd8c0`

- **Who calls it.** One direct caller, `f_82c3d740`, the method in slot 51 of the vtable `0x84b45e18`. That vtable is
  GameActor's: `f_83392300` registers the class creator `f_80ad3230` under the name `"GameActor"` in a registry of
  actor classes, and `f_80ad3230` stores that vtable (through the GOT entry `0x84ca3838`, plus 16). Link's actor has the
  same vtable (`host/game/player.h` `GAME_PLAYER_VTABLE`); so do the other actors, which is why Longshot's player check
  (`host/hos_main.c` `hos_oot_is_player`) also reads a name. `f_82c3d740` names `_bsa__ActionSeqPoeLandBattle`, an
  enemy's action sequence, which fits a method every actor class shares. Nothing points at `f_804bd8c0` from data.
- **Its object.** `f_82c3d740` passes `components[+0x2b8]`, where `components` is the actor's `+0x270`. The getter
  `f_80853e00` (`actor -> [actor+0x270] -> [+0x2b8]`, 120 callers) is what the event queries use to reach an actor's
  **life component**; its class's vtable is `0x84b6c460` (`f_809c4880`, its destructor, stores it).
- **The damage write.** The life is `[component+0x1c10]`'s `+8`, its maximum `[component+0x1c18]`'s `+8`: the event
  query `QueryActorLife` (its execute `f_829cfbc0`) reads both there. At `+0x3f0` the hit is
  `[+0x1350] + [+0x228] (+ more on one path)`, `max(raw, 0)` at `+0x3fc`; then `w12 = min(life - hit, max)`, 0 when
  below, and `cas w11, w12, [x13]` at `+0x438`. It runs **every frame for every actor with a life parameter**, with a hit
  of 0 most frames (then `w12` is the life itself, or the maximum when the life is above it: a clamp that lowers the
  life with a hit of 0). A failed swap (`b.ne` at `+0x440`) takes the life it found (`mov w10, w11` at `+0x1294`) and goes
  back to `+0x410`, which computes `w12` from `w9` again and reaches the write, and its hooks, again: neither the rule
  nor the Debug tab's guard may change `x9`.
- **The other life writes.** A second compare-and-swap at `+0x610` adds `min([+0x18d8] (+ more), max - life)` to the life:
  a heal, which lowers the life only when it is above the maximum (a clamp). A third at `+0x14a4` is the same kind of
  addition on another path. `f_82e68030` lowers the maximum by `w1` (its own compare-and-swaps at `[+0x1c18]+8`) and then
  holds the life to the new maximum (`and w10, w10, w10, asr #31` and a compare-and-swap at `[+0x1c10]+8`): a clamp, not
  a hit. No rule applies at any of these: they are not hits. (The Debug tab's `player.lifeWrite` guards the second, scaling
  what it takes off when it lowers Link's life; that is the Debug tab's choice and unchanged.)
- **The source.** `+0x1370` bit 0 is set (`bfxil w9, w8, #0, #1` from a local the hits' registration filled, at
  `+0xa54`) on the path that registers this frame's hits, which comes before the damage write; the apply copies it to
  `+0x18b8` at `+0x1188`, after the write, where `QueryGetLastInternalDamageIsDamagedFromPlayer` (`f_82a361a0`) reads
  it. So at the write `+0x1370` is this hit's and `+0x18b8` the last hit's: the rules read `+0x1370`. That bit 0 means
  "Link dealt it" is the query's name for the copy, read from the code; a run confirms it (below). The attacker itself
  is behind `QueryGetLastAttackerInfoFromExternalDamageCalculator` (`f_80d17100`), whose record is an actor link;
  resolving it at the write was not attempted, so a rule cannot name the attacker's type yet (`where.source` is left
  out of the API, not faked).
- **A kill.** A life written as 0 is a kill; the actor's death has its own component (`components[+0x1c0]`, read by
  `QueryDeathIsDead`), not used here.

### Registering scripted damage

`actors.damage(actor, amount, source)` queues an independent request, taken once at the actor's update through the
`actors.writes` table. Unlike setters, hits never merge with a waiting request: two calls mean two registrations.
A ticket claimed by a worker stays reserved until that worker completes the native call. `source` is any listed actor;
its handle is retained with the request, and its address and components are checked again on the worker before the call.

The native registrar is `f_804a58d0`, with the life component's internal damage object (`life + 0x1338`) as x0,
zero as x1, and a 0x28-byte record as x2. The record contains amount at +0, internal type 9 at +0x14, attribute 1
at +0x20, and player attribution flag 1 at +0x24. Other fields are zero. With that attribution flag the registrar's
collision-context check returns without following x1. Its record insertion copies 0x28 bytes, so the caller's guest
stack record is used only synchronously. The registration updates internal hit state; the regular life apply later
in the same actor update applies damage rules and subtracts health. The host never sets life or requests deletion.

This is direct scripted damage declared as coming from the supplied actor, not a reconstructed weapon collision. It
does not supply a shield intersection, hit location, external attacker link or weapon-specific reaction. Damage amounts
are bounded
to 1..65535. Player targets, dead targets, stale target or source handles, changed components, and invalid stacks are
refused. The retained source makes the API ready for multiplayer and other actor routing, but the native record still
carries only the game's player-attribution flag; correct non-player `sourceKind` and actor-specific reactions need the
external-attacker link to be traced and tested.

Local Windows game run, 2026-11-21: a spawned red Tektite on Death Mountain Trail took a nonlethal hit from 2 to 1,
then a lethal hit to 0. Both `damaged` events reported sourceKind `player`; `died` fired, a green rupee appeared,
and the engine removed the actor 74 frames later, without a remove call from the probe. The headless test did not
visually assess animation quality. Other enemy reactions and full weapon collision semantics remain unverified.
The reproducible probe is `tests/game-features/damage`; game-free queue checks are in `test_game_actors.py` and
`test_modapi_damage.py`.

### The actors: GameActor and its method

- **No list found.** `"ActorMgr"`, `"ActorList"` and `createActorAndConnectSync` are named in the code, but which object
  holds the live actors and in what order was not traced to the end. The service does not need it: every GameActor's
  frame calls `f_82c3d740` (above), so a hook at its entry sees each live actor that the game updates.
- **Each frame?** `f_82c3d740` applies the frame's hits through `f_804bd8c0`, which clears and recomputes its
  per-frame fields first (`str wzr, [x0, #0x1c20]`, its flags cleared with `ldclr`): a once-a-frame method. Whether the
  game skips actors far from Link (frozen out of range) was not read: the service treats an actor not updated for three
  frames that updated others as gone, and says so.
- **What is read.** The type: the name of the actor's life parameters (the life component's resource record `+0x10`,
  its name at `+0x58`: `Pot` for every pot, `Enemy_Octorok`, `Player` for Link), or, for an actor with no life
  component, its actor file's name; a word of letters, digits and `_` (anything else is "not readable"). It is not
  the name `spawn` takes, which is always the actor file's (`Obj_Pot_A_01`). The file: every actor's own, the text
  `[actor + 0x260]` points to (the name a spawn checks its actor by, at the take and the delete: below), read with the
  same check, its text once an actor and again only when the pointer changes, so a poll costs one load more an actor;
  an actor whose file is another, or readable for the first time, is a new actor, as for its type. It is what tells
  apart the actors of one type: every pot is `Pot`, every character `NpcCommon`, many objects `Obj_Invincible`; the
  position from `+0x31c` (three floats in
  metres, finite and within 1e6), life and maximum from the life component. All through bounded reads
  (`game_peek`), at the acquire phase, while the job threads may be updating or deleting actors: a deleted actor's
  memory may be read, which is never a crash and at worst a value one frame late; an actor whose memory no longer holds
  GameActor's vtable is removed at once.
- **A new actor at an old address.** GameActor's creator keeps no serial the service could find, so another actor in a
  deleted one's memory is told by what changed: its components or its life component at other addresses (the game makes
  them with each actor), another type, a type readable for the first time, or a dead actor alive again (a reused one of
  the same type, or one the game revived: a new actor either way). What none of these tells (the same type, its
  components at the same addresses, not dead) is taken for the same actor: a run says how often that happens.

### Spawning

What the game creates actors with, read from its code (nothing of it run):

- **The general create, `f_80392a70`.** `ExecuteGenericRequestCreateActor`'s enter (`f_827062b0`) reads its parameters
  `ActorName`, `InstanceName`, `Pos`, `Rot` (a 3 by 3 rotation, the identity by default) and `IsDeleteWhenLeave`, lays
  out a create record on its stack (the position, the rotation, three words of a global, the instance's name, flags)
  and calls `f_80392a70(the actor manager, &name, &record, &request, 1, 0, 0, 0)` with three more on the stack. 37
  places call it, the AI's spawners among them (`f_82e21a90` three times), so it is called from the job threads too.
- **It is asynchronous.** It returns at once with a request (`[request]`, its state in the low 16 bits of its first
  word: 0 not yet, 4 failed; `f_80b4fae0`, `f_80b4fb90`). The action's update polls it each frame (`f_83acef60`) and,
  once the actor exists, turns the request into an actor link (`f_82706500`, the link beside the request); its leave
  deletes the actor when `IsDeleteWhenLeave` (`f_80965e80`), then releases the link (`f_8022b6f0`) and the request
  (`f_80b4fa30`). The request and the link live in the event's own memory for as long as the event runs.
- **The actor holders' actions** (`OneShotActorHolderTryRequestCreateActor`'s execute `f_8095f340`, the
  `...WithActorFileName` one `f_80d472f0`) create only what the event's own actor's holder (`components[+0x110]`, a
  table by the name's hash) declared, beside that actor: not a type at a position of the caller's choosing.

**How it is built** (`host/game/spawn.c`, taken from co-op's pull request
[#68](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68) by mooki, whose `host/oot_coop_players.c` makes the other
players' bodies this way, proven in two-game runs). The steps the paragraph above called for, as #68 found them:

- **The cells** live in the host's block of the guest's system region (`hos_sys_alloc`, never freed: the game keeps their
  addresses over frames), one block of `0x120` bytes a slot: the name cell (the create's `x1` points at it, and it at the
  name's text), the request cell (`x3`), the outcome word, the placement (`x2`: `+0x00` the position, `+0x0c` the 3x3 by
  rows, `+0x30` the scale 1, 1, 1, `+0x40` a pointer to `""` at `0x83f04f8c`, `+0x98` the byte 1, as the game's own node
  that makes an actor in play sets it) and the matcher.
- **The create**: `f_80392a70([0x84eb1888], &name, &placement, &request, 1, 0, 0, 0)` with `0`, `&outcome`, `0` on the
  stack (below the hook's stack pointer, `x31 - 0x100`); bit 0 of its answer and a request in the cell say it was taken.
- **The take**: the request's state is the low 16 bits of its first word; at 3 (made) `f_8038fbd0(request, 1, 0)` hands
  over the actor, which then enters the map (state 4 at `+0x2c`); at 4 (given up) the request is dropped
  (`f_8038fde0(request)`); at 5 or 6 (failed) cancelled. Not made in 20 s: cancelled.
- **The cancel** of a request not taken: `f_80b4e020([[0x84eb0d90] + 0x458], &{0x84c795e0, &request})` finds it in the
  queue of pending creates; found, `f_80b4e6e0(request, 1)` frees it, else `f_80b4e2e0(request, 1)` deletes its actor.
- **The placement**, once at the take: `f_80c8fd60(actor, 3x4 by rows, 0)`, and the actor's own copies (`+0x31c`,
  `+0x328`, `+0x2ec`, `+0x2f8`).
- **The delete**: `f_800c6490(actor, 0)`, only while the actor is still the one taken: its number (`+0x18`) and file name
  (`[+0x260]`) as noted at the take, its state 3 or 4. That is the engine's own stale-handle test (the model bind's
  `f_829108c0` checks an actor link the same way: an id that must still match, a state not 7 to 11, being torn down),
  made on the actor, as the take hands over the actor, not a link; an actor the game removed (killed, gone with its
  map), or another in its memory, is never deleted again. The same create and delete are what the game's own
  equipment uses (`f_82e17b20` calls `f_80392a70` directly; replacing a piece reaches `f_800c6490`), read from the code.
- **The threads**: every call is made from Link's update (`hos_oot_lift_player`), on the guest worker that updates him,
  as #68 does and as the game's own actors ask for actors from their updates; the acquire phase only fills a slot and
  reads what came of it (a slot's state is the hand-over, stored with release and read with acquire).
- **The gate** (#68's): closed while no save is played (the script API's game mode and save), a save loads (the Bool
  `0xf5deef0a`), a scene changes (the Bools `0x9a9506e7`, `0xf8633c7f`, `0xf96989b6`, `0xe19dfdd6`), or the play clock
  (the UInt `0xe573f564`) has not ticked since it was first read or jumped: what was asked is cancelled and what exists
  deleted at once, as #68 removes its bodies at a map change or a load. Held while the clock stands 2.5 s (a menu, a
  pause) or an event plays (EventMgr `+104`): nothing asked, taken, placed or removed. Active otherwise.
- **Parity (gate 5)**: with no slot in use Link's update reads one word and returns, and the acquire phase one more.

The script API (`host/modapi/spawn.c`) keeps each mod's spawns. It checks at the call: the type is the game's name of
an actor file (1 to 63 letters, digits and `_`) or `:id` for the mod's own content actor, the position within 1e6 m,
the angles within 3,600 degrees. The Promise settles with the actor service's key once the list has the actor (found by
its address; the service is watched while a key is wanted), and with null when the slot ends first, when the made actor
is not listed within 120 frames (it is removed), or at the next frame when the call came outside play (the title, a
load). `remove` takes the mod's own only; everything a mod spawned is removed when it stops or reloads. The limits: 16
a mod at once and 8 calls in 60 frames (each a `LimitError`), 64 slots for every mod together. In a co-op room
(`modrt_coop_room`, 0 until co-op lands) `spawn_route` refuses with NotAvailableError: the one place where a spawn
becomes a shared-world event of co-op's when #68 lands.
`OneShotGenericDeleteThisActor` (`f_80c906f0`'s execute) is not used: `f_800c6490` is #68's.

### Writes to actors

`OneShotLifeSetOwnLife` (`f_82907fc0`) sets an actor's life through a virtual method of what the life component's
getter returns, with a small record; what that method does (it compares the record's second word with a range of
constants) was not read far enough to call it. The write is made in the field instead, as the game's own apply makes
it:

- **Where.** The site `actors.write`: the entry of GameActor's per-frame method `f_82c3d740` (after `actors.update` at
  the same instruction, which records the actor). That method runs on the thread updating the actor, so a write there is
  the actor's own thread's, never the main thread's racing it; the frame's hits are applied later in the same method
  (`f_804bd8c0`, at `+0x67c`), on top of the written life.
- **How it gets there.** The mods' `setLife` and `setPosition` are checked and queued at the call (main thread), and
  after every update listener the frame's writes go to the actor service (`game_actors_writes`), which resolves each
  to its actor (address, components, life component), merges them with the writes still pending (one entry per actor,
  the later field wins) and publishes one table, sorted by actor, as `actors.writes`. The site's inline rule
  (`actor_writes`) loads the table's pointer (relaxed): no table, nothing more; a table, the reader count around
  `hos_actor_writes`, which binary-searches the actor and takes its entry's ticket with a compare-and-swap (one taker,
  ever: the ticket carries the table's epoch, so a site still holding an older table cannot take a write handed on to a
  newer one or dropped). It checks the actor is the one queued (GameActor's class, its components where they were).
- **Life.** The life parameter (`[component+0x1c10]+8`), written with a compare-and-swap (the game's own writes of it
  are compare-and-swaps, its apply's three and the maximum's clamp), held to the maximum read then. Only a value from
  1 to the maximum, of an actor alive (life above 0) and not Link: a defeat is the game's (the death component reacts to
  the hit, not read), and Link's life is the flag `PlayerStatus.Life` (`player.set`), which the game keeps in step with
  his component.
- **Position.** The actor's character controller, by the chain Link's has (`components[+0x50]`, `+0x20`, `+0x10`,
  `+0x08`: `OneShotPhysicsCctChangePosition`'s), whose class has `f_806d2530` at vtable `+0xe8`, called with `game_call`
  on the actor's thread with the point below the caller's stack, as the Debug tab's flight does inside Link's update. An
  actor without such a controller is not moved: `setPosition` answers false at the call.
- **Not taken.** A write still waiting after `GAME_ACTOR_WRITE_FRAMES` (3) frames is dropped with a compare-and-swap of
  its ticket, so a site loading the table late cannot take it after. With nothing pending, nothing is published and the
  site is one relaxed load.

### The actors' other fields

Found as the rest: each from the game's own event queries and actions (their `Execute` read with capstone, the classes
named by their name methods), on build e0f3ccfa. The person you work for shared **notes from a working implementation**
(on game build 1.1.1: "the notes" below); where they name a field or a function, it was checked against this build's
code before use, and the table says so. Every offset here is in `host/game/actors.h`.

| Field | Where | Evidence | Sure |
|---|---|---|---|
| rotation | a 3x3 by rows at `+0x328` (just after the position), its columns the local axes in world space, forward (+z) the third | `QueryActorGetRotationFromActorLink` (`f_829caf30`) copies the nine floats `+0x328`..`+0x348` into its `Mat33f`; `QueryActorGetForwardDir` (`f_829c5ec0`) and `QueryMathGetActorForwardVec` read `+0x330`, `+0x33c`, `+0x348` as the forward vector, (0, 0, 1) without an actor. The notes: the same offset (+808), yaw `atan2(+816, +840)` (ours: `atan2(m[2], m[8])`) | High for the field; a run confirms the angles' signs on screen |
| scale | three floats at `+0x34c` | `ExecuteActorChangeScale` (`f_82641fb0`) compares and stores them, then tells each component (vtable `+0x70`, with the old and new scale) | High; read only (the write is that per-component loop) |
| velocity | the main rigid body (`components[+0x50] -> +0x20 -> +0x190`), linear at `+0xe0`, angular at `+0xec` | `QueryPhysicsGetActorVelocity` (`f_808543d0`) copies `+0xe0` to its `LinearVelocity` and `+0xec` to its `AngularVelocity` (its parameter names, set up by `f_805bc0e0`); `OneShotPhysicsRigidBodySetVelocityMps` (`f_80993f30`) sets the same body with `f_8014dbe0` (which reads `+0xe0` back under the body's lock at `+0x38`). The character controller's own body (`controller+0x20`) has its velocity at `+0xe0` too (its vtable `+0x120`, `f_838b3f40`, what `QueryPhysicsCctGetLinearVelocity` calls): read when there is no main body. The notes: the same chain (+80, +32, +400) and offsets (+224, +236) | High for the field; medium for metres a second (the setters are named `...Mps`); read without the body's lock (a torn read is caught by the finite check, not told apart) |
| onGround | the controller's state record `[controller+0x48]`: its `+0x58` an index, below 3 into the pointers at `+0x40` (else the first), whose record's u32 `+0x10` is 0 on the ground | `QueryPhysicsCctIsOnGround` (`f_82acba20`) reads exactly that chain and answers `== 0` | Medium (the query's meaning; not run) |
| visible | the model controller `components[+0x260]`, its byte `+0xe5` | `OneShotSetModelVisible` (`f_82959ea0`) stores its `Bool` there and ORs `0x800` into the u32 at `+0x120` when it changes. (`OneShotGameModelControllerSetVisible`, `f_828fdea0`, keeps another flag, bit 2 of `+0xe4`, for other reasons a model is hidden: not read.) The notes: the same offsets (+608, +229, +288) | Medium: `visible` is that flag, not whether the model is drawn |
| lift | below | | |

Writes, each the game's own setter, called on the actor's thread from the site `actors.write` with `game_call` and its
arguments below the caller's stack (as `setPosition` already did):

| Write | Through | Evidence |
|---|---|---|
| rotation (character) | the controller's vtable `+0x110`, `f_806d8910(controller, Mat33f*)`: builds the 3x4 with the body's own translation and sets it (vtable `+0x250`, mode 2) | `OneShotCctChangeRotation` (`f_828dda70`): the controller chain, then `+0x110` with its `Mat33F` parameter |
| velocity (character) | the controller's vtable `+0x78`, `f_80559cd0(controller, Vec3f*)`: direction (`+0x50`) and speed (`+0x70`) | `ExecutePhysicsCctSetLinearVelocityMps`'s update (`f_827abe90`): `+0x78` with its `LinearVelocity`. An `Execute` (every frame): a character's own behaviour sets its velocity again |
| position, rotation (rigid body) | `f_806d21c0(body, Mat34f*)`, the body's transform, by rows; the actor's own rotation or position of that frame completes it | `OneShotPhysicsRigidBodyChangePositionAndRotation` (`f_82926910`): zero velocities, then `f_806d21c0` with its `Mat34F`. The notes: the same function, "confirmed on screen" on their build; it takes the body's lock |
| velocity (rigid body) | `f_8014dbe0(body, Vec3f*, 0)` | `OneShotPhysicsRigidBodySetVelocityMps` (`f_80993f30`): `f_8014dbe0(body, LinearVelocity, 0)`, then `f_8014b790` for the angular. The notes: the same, confirmed on screen (bombs released with a velocity fly) |
| visible | the model controller's byte `+0xe5` and the `0x800` bit of its `+0x120` (an atomic OR), as the action | `OneShotSetModelVisible` (above) |

A character that has a controller is never written through its rigid body (the controller drives it); a controller of
another class (its vtable slot not the game's method) is not written at all. The notes apply their writes at the exit of
the actor's movement update (`f_82c415e0`, "the one point nothing rewrites afterwards"); ours stay at the entry of its
per-frame method (`f_82c3d740`, the existing site): the controller's methods are requests applied at its next step, and
the body's setters take its lock. Whether a rotation written there sticks is for a run (the notes found raw writes of
the 3x3 do not always: the game recomputes some actors' rotation each frame; ours go through the setters).

**Not written: scale** (the game's change is a loop telling every component, not one setter), **position or
rotation as raw floats** (`+0x31c`, `+0x328` are a per-frame copy the game refreshes from the body or controller, as the
notes found).

**Not found yet**: a behaviour state or AI node name common to actors (they run AINB trees; the notes read state from
components instead, as here), an actor's target, its alertness. Not shipped.

### Lifting and throwing

The liftable component, `components[+0x2c0]` (the getter `f_8058c7d0`), has an active bit (byte `+0x28`, bit 0) and its
state (u32 `+0x2c`). The game's queries read it so: `QueryLiftableIsBindState` (`f_82a6a600`) is "active and state in
{2, 3, 4, 8}" (the mask `0x11c`; 10 when not active), `QueryLiftableIsThrownState` (`f_82a6b220`) state 6,
`QueryLiftableIsFall` (`f_82a6a770`) and `QueryLiftableGetLastFallReason` state 7 (the reason at `+0x188`),
`QueryLiftableIsPutState` (`f_82a6aeb0`) 8 or 9, `QueryLiftableStateIsSetup` 1; `QueryLiftableGetLastCalcedThrownVelocity`
(`f_82a69bf0`) copies the three floats at `+0x17c`; `QueryLiftableGetLifterLink` resolves an actor link at `+0xc0`. The
notes name every state, confirmed on screen on their build: 0 free, 2 lifting, 3 carried, 4 putting down, 5 put down,
6 thrown, 7 went off in hand, 8 putting away, 9 put away; the query functions they name are at the same addresses here
(`f_82a6a600`, `f_82a6b220`, `f_82a6aeb0`). `LiftState` uses those names, `fell` for 7 (the game's own name is "Fall").
The lifter (Link's side) is `components[+0x2c8]`, state at `+0x2b0` (0 nothing, 1 set up, 2 only lifting:
`QueryLifterIsState...`): not read.

The events are polled: at the acquire phase the list's poll reads each listed actor's state (the same bounded reads as
its life) and compares it with the poll before (`note_lift` in `host/game/actors.c`): lifted when it becomes bound,
thrown when it becomes 6, dropped when it leaves the bound states for anything but 6 (`fell` when 7). Not a site: the
state is written in many places of the liftable's own code, and the state field is what the game's queries read, so the
poll sees what the game's behaviour sees, a frame at a time (a state held less than a frame is missed). It costs nothing
with no mod holding `actors.read` (the poll is off) and adds no site.

**Who lifted**: the link at `+0xc0` needs the game's link resolution (`f_80399ca0`, which takes a reference): not
called from the main thread, so not offered.

### Bombs

**Lighting one: `actors.light`.** Writing a bomb's Shootable component froze its logic (the notes); answering its
behaviour tree's query lights it. `QueryShootableGetState`'s execute, `f_82b03400` on this build too (the notes' address):

- the node is `x0`; its actor is `node +8 -> +8 -> +0x1f0` (the notes: the same chain), whose components' `+0x3d0` is
  the Shootable component: an active bit (byte `+0x20`, bit 0) and its state (u32 `+0x24`, 6 read as 0);
- every path ends at one store, `str w19, [x8]` at `+0xa4`, through the node's answer pointer (`[node+0x20] & ~3`);
  `x0` is the node plus 0x20 there, on every path (the two pre-indexed loads `ldr x8, [x0, #0x20]!` at `+0x34` and
  `+0x8c`, the site's guards);
- the site `actors.lights` is an **inline table rule** before that store (`actor_lights`, `nx2/hooks.py` `TABLE_ANSWER`):
  with no light published, one relaxed load; with one, `hos_actor_lights` (`host/game/actors.c`) reads the node's actor
  with bounded reads and answers 2 for an actor in the table (its components where they were when it was lit), the
  game's own answer for every other. That is the [worker-outcome rule](hooks.md#who-may-change-the-outcome)'s inline rule:
  the outcome is the compiler's C over a table the main thread published, never a mod's callback;
- `actors.light(actor)` checks at the call (in play, listed, a GameActor with a Shootable component), is queued for
  the frame and handed over after the update listeners; the service publishes the lit actors for
  `GAME_ACTOR_LIGHT_FRAMES` (4) frames, then takes the table back. "A few ticks" is the notes'; 4 frames is a choice a
  run confirms (too few may miss a tree that asks only every other frame; the countdown is the bomb's own either way).

Which other actors have a Shootable component and what their trees do when told 2 (a torch? a Deku stick?) is theirs:
the API says so. **Not found: the fuse's time left.** The explosion is the **chemical** component's
(`components[+0x198]`, `QueryChecmicalGetState`, `f_808f7df0`: `IsBurning`, `IsBurnt`, `IsExplode` from a per-body
function with virtual calls), and the countdown lives in the bomb's tree (its parameters `ExplodeTime`, `IgnitionFrame`
are resource data, the elapsed time a node's own): no field to read was found, so `fuse` is not offered.

### Each hit: `actors.damaged`

The damage rules' site (`rules.lifeHit`) already reaches every write that lowers an actor's life with the hit in hand.
While a running mod with `actors.read` listens to `actors.damaged`, `host/game/rules.c` publishes its table even with no
rule, with a flag to note (`game_rules_damage_watch`); `hos_rules_life` then notes each lowering write after the rules
(the life component, the life before, the life the rules wrote, the hit after the rules, the source bit) into a ring of
256 notes, a sequence lock per note: no lock, no call, no allocation on the game's thread. At the acquire phase, after
the list's poll, `host/modapi/actors.c` takes the notes and names each by its life component in the list
(`game_actors_by_life`); one the list does not have (not yet seen, or unwatched) is left out. With no listener the flag
is off and the table is the rules' alone, as before (gate 5).

- **One note per hit.** A failed compare-and-swap goes through the site again with the same hit: a per-thread record
  (the component, the hit, the take's epoch) folds the second pass. Two real hits of the same size on one actor
  between two takes on one thread would fold too; the game applies an actor's hits once a frame, summed, so that needs
  two game frames between two acquire phases.
- **For Link**, the amount is the hit after the mods' rules, before the Debug tab's Damage taken (which scales it after,
  at the same write).
- **Lost**: past 256 notes between two takes the oldest go (counted, `game_rules_damage_lost`).

### An actor's life at spawn

`f_808f8c50` sets a life component's maximum and life from the actor's data. Its two callers are the component class's
own methods (vtable `0x84b6c460`): its set-up at the actor's creation (`f_82e63210`, after it makes the two parameter
cells at `+0x1c10` and `+0x1c18`) and its reset (`f_808f9310`, unless a Bool of its resource says to keep the life). In it
(`x19` the component):

1. a component synced with the save (u32 `+0x1d1c` is 1: Link's) reaches neither store;
2. the maximum: the placement's own Int parameter when above 0, else its LifeParam resource's, plus a bonus parameter;
   stored with `str w8, [x9, #8]` at `+0x19c`, `x9` the maximum's cell;
3. the life: the placement's `Life_InitLife` when 0 or more, else 0 by a Bool, else the maximum loaded again from its
   cell (so the ruled one); stored with `str w8, [x9, #8]` at `+0x35c`, `x9` the life's cell.

The sites `rules.lifeInitMax` and `rules.lifeInit` are inline table rules before those stores, over the table
`rules.spawn` (the `rules.actorLife` rules: side `GAME_RULE_SPAWN` of the one rule list, published apart). The maximum
is ruled as the damage rules rule a hit (scales, adds, the largest min, the smallest max), at least 1; the life's store
that follows on the same thread, for the same component, is held to the ruled maximum when above it (a placement's own
life below it stays). Both check the cell is the component's own and leave Link out (his class and the name `Player`).

### Link's position: `player.setPosition`

The actor writes take an address as well as a handle (`GameActorWrite.address`, id 0: host code that holds the actor,
checked a GameActor there when queued and again by the site). `player.setPosition` (permission `state.write`) queues
Link's actor (`game_player_actor`: the player service's, while he is present) with a position; `actors.write` at his
per-frame method's entry calls his controller's `ChangePosition` there, as `setPosition` does for any character. No
`actors.read` is needed and the list is not involved. The notes make the same call in his movement update
(`f_82c415e0`, where the Debug tab's flight calls it every frame): the method is a request the controller applies at its
next step, so either point of his frame should do; a run confirms it lands where aimed.

### Torn and half-built actors

The notes' only crash was a scan meeting an actor mid-construction or teardown, with garbage names and component
pointers of `0xffffffffffffffff`. The service follows only 8-aligned pointers, and every field of one is read with `game_peek_at`
(or written through `game_guest_at`, both `host/game/flags.c`'s): the pointer plus the offset is refused when the sum
would wrap past 2^64, lies below the guest's first megabyte or leaves the guest window, so a torn pointer's field is
never read at a low address. An earlier write path checked
only that the life parameter's pointer was not 0 before writing at it plus 8: a torn `0xffff...` pointer would have
written near guest address 0; it is checked now. Names stay a word of letters, digits and `_`, or unread.
`tests/game_actor_fields_test.c` lists such actors and queues a write to one.

### Attaching

**The model bind** (read from the lifted code of this build; one game run has made a bind: "The first bind made", below). An actor's ModelBind component is its
components' `+0x18` (class `0x84c81350`: the vtable its constructor `f_83b3d8a0` stores, the image's one pointer to
it `[0x84ca7960] + 0x10`; the constructor sets the fields below: `+0x38` `0xffffffff`, the link at `+0x70` with id -1,
the name's buffer at `+0x94` with its capacity `0x100`, `+0x1a0`..`+0x1a8` 0. The notes' `0x84c81388` is `0x38` into that
table and no object holds it: the first game run refused a pot for it. A subclass, such as `0x84b6f1d8`, whose set-up and
calc are its own, is refused). It keeps the bound parent as an actor link at `+0x70` (`+0x78` the parent's
handle object, `+0x80` its id, -1 while nothing is bound), the bone's name in a buffer at `+0x88` (its capacity at
`+0x90`), the bind type at `+0x1a0`, flags at `+0x1a4`, and the offset from the bone at `+0x40..+0x6f`, a 3x4 by rows
(the rotation, the translation in the fourth lane). Its vtable's `+0x68` (`f_8097f570`) reads the `ModelBind` settings
at set-up and clears any old bind; its `+0xf8` (`f_83b3dea0`) is the per-frame calc: the bone resolved by name once
(`f_801d3460`, into `+0x38`/`+0x3a`; `0xffff`: not yet), its world matrix from the parent's model instance, times the
offset, given to the caller as the child's transform.

- **The action's request.** `OneShotModelBindSetModelBind`'s execute (`f_829108c0`) checks its actor link to the parent
  (the link's handle object's `+0x48` is still the id, the actor's state at `+0x2c` not 7 to 11), builds a request on
  its stack and calls `f_808b01e0(component, &request)`, which clears the old bind first (`f_80980340`) and reads:
  `+0x08` an actor link to the parent; `+0x10` a second, empty link (its class `[0x84c9e270] + 0x10`, id -1 at `+0x20`,
  the byte at `+0x24` 1), used when its id is set; `+0x28` the bone's name, set when `+0x30` is 1; `+0x38` the bind
  type (7: unchanged; the action passes 0); `+0x3c` a flag for bit 0 of `+0x1a4`, set when `+0x3d` is 1 (the action
  passes its own parameter, `node + 0x48`); `+0x3e`/`+0x3f` the same for bit 6 (not set); `+0x40..+0x6f` the offset
  matrix (NaN at `+0x40`: unchanged; the action passes NaN and writes the matrix into the component itself after);
  `+0x70`, `+0x7c`: a rotation and a translation used only when `+0x40` is NaN; `+0x88` 1 (then a check of the bound
  actor sets bit 1); `+0x89..+0x8b` 0; `+0x8c` NaN.
- **The link.** An actor link is `{+0x00 its class, +0x08 the actor's handle object, +0x10 the actor's id, +0x14..+0x17
  bytes}`. `f_802dc200`, the link copy, calls `f_802dc440(link, actor, 0)` to point an empty link at an actor:
  `+0x08 = [actor + 0x1b0]` (the handle object, whose `+0x40` is the actor and `+0x48` its id), `+0x10 = [actor + 0x18]`.
  With 0 it takes no reference.
- **How it is built** (`host/game/attach.c`): a slot's cells (`0x100` bytes in the host's block of the guest's system
  region, never freed) hold the request, the parent's link and the bone's name. At the child's own update (the site
  `actors.bind`, at the entry of GameActor's method `f_82c3d740`, after `actors.write`, on the thread about to update
  it: the action runs from the child's own tree) it checks the child's component is not bound (`+0x80` -1: else the
  game's bind stands, BUSY) and the parent is alive (the stale-handle test, on the actor), points the link at the
  parent with `f_802dc440`, fills the request as the action does (the type and the offset the mod's, `+0x3c` 1), calls
  `f_808b01e0`, and counts it made when the component names the parent. A detach is `f_80980340(component)`, made only
  while the component still names this slot's parent (else the game rebound it: REPLACED, nothing cleared). Attaching
  an actor again is its clear and its new bind in one update (the table puts a child's clears before its bind).
- **What is offered**: the bind types by the enum's names (in order in the image at `0x83f19f80`, and the calc's
  branches fit them): `RotTrans` 0, `RotYOnlyTrans` 1, `ScaleRotTrans` 2, `Trans` 3, `TransModelRot` 4, `ScaleTrans` 6.
  `MultiBone` (5: sub-binds at `+0x1a8`/`+0x1b0`, run by `f_83b3de10`) is not.
- **The first bind made** (a game run, 2026-11-20): a spawned pot (`Obj_Pot_A_01`) bound to Link's `Weapon_R`,
  "trans", 0.2 m: the host logged the game's bind made, and in the same frame the actor service saw the pot die
  (1,000,000,000 damage, its source not Link: `other`), a green rupee spawn, and the game remove the pot. So the bind
  moves the child (the calc's transform is taken), and the pot, breakable, did not survive being put inside Link's
  body. Why it broke was not traced: its own reaction to contact with Link's body, or the jump of 2 m in one frame (the
  calc places the child; its body is not carried there gently) are the two candidates. The game's own carry does more
  than bind: the Liftable's pick-up (`f_82e6acb0`), after it adds its joint (`f_8019fb50`), sets bits of its own
  `+0x270` and, from `0x82e6afac`, walks a table of the lifted actor's (components `+0x268` -> `+0x20`: 0x90-byte
  entries, count `+0x40`, array `+0x48`, each looked up by its first word with `f_80d11060`), setting each one's state
  (`+0x04`) to 3 and a float from the body's inverse mass (`+0x13c`) and, in a second pass, three floats raised to
  at least 1000. Those may be what keep a carried pot whole (thresholds); the component was not identified and its undo
  at the put-down not read, so the attacher writes none of it: a mod is told (`an attachment ended (the child died:
  ...)` in the log, `attached()` false, `died`), and the docs say to bind a breakable actor clear of the parent's body
  or to bind one that does not break. The game test now binds a Deku stick (`Weapon_DekuStick`: equipment, whose pack
  has the `ModelBind` settings `EquipmentCommon`, the ones the game binds in Link's hand) at the bone, and a pot 0.6 m
  from it.
- **Unconfirmed in the code**: what bit 0 of `+0x1a4` does (the action sets it from its own parameter; `host/game/attach.c`
  sets it to 1, read as "enabled": the clear sets it from the settings' `+0x9e`); whether the calc's caller is reached
  for an actor that has no `ModelBind` settings of its own (a pot or an enemy may set its component up empty); what the
  child's own physics and behaviour do while bound (the calc gives its transform; its controller may also move it).
- **The script API** (`host/modapi/attach.c`): checked at the call (the bone 1 to 63 printable characters, the offset
  within 1,000 m, the angles within 3,600 degrees; the child never Link nor the parent; one another mod attached
  refused; a child the game holds: liftable bound, or its component bound, refused with false), 16 a mod, 64 slots in
  all. The actor service's poll ends them: a child removed is forgotten (nothing to clear), a child or a parent that
  died, or a parent removed, is cleared. A mod that stops or reloads has its binds cleared. In a co-op room
  (`modrt_coop_room`) it is NotAvailableError, as spawning is.
- **Parity (gate 5)**: with nothing asked, no table is published: the site is one relaxed load at each actor's update,
  and the acquire phase a load or two.

**The physics joint, not built.** The Liftable's carry is a fixed joint between two rigid bodies: made once at set-up
(`f_80c07c00(&cinfo, heap)`, the creation info `"LiftableConstraint"`, 0.3, 1000, 0.1, 0.25, 100, 10, two identity
frames), bound at pick-up (`f_8097bc40(constraint, the lifted body, the lifter's body)`, `f_8097c260(constraint,
&pose, lifter body + 0x80, &pose)`, then `f_8019fb50` adds it to the world) and removed with `f_8097c610`.
`f_8097c260` inverts its first and second arguments (each a 3x4 by rows), so the pose is a world frame both bodies'
frames are taken from; `f_8097bd60` keeps the bodies as ids (`+0x160` of each), never their pointers. Two things stop
it here: the create allocates from the heap it is given (the Liftable passes its set-up's `[x1 + 8]`; null takes the
calling thread's current heap, else `[[0x84c9dff0] + 8]`), and where an actor keeps that heap after its set-up was not
found, so a mod's constraint has no heap the code shows lives as long as it; and no free was found, while what the
world does with a constraint in it whose body was deleted (a map change, an enemy defeated) was not read.

### Answers

A query node's main function (its vtable `+0xa0`) reads its actor at `node +8 -> +8 -> +0x1f0` and stores its answer
through the pointer at `node + 0x20` (masked with `~3`), after comparing it with the answer before (a change calls the
notifier `f_83c61cf0`/`f_83c61d00` with the game's own value). Answering one is the bombs' lights generalised: a site
just before the store, an inline table rule (`query_answer`, `nx2/hooks.py`), which with no table is one relaxed load,
and with one calls `hos_query_answer` (`host/game/queries.c`): the node's actor found in the table (sorted by address,
its components where they were) answers the mod's value, every other the game's. The mods' functions never run on the
game's threads ([the worker-outcome rule](hooks.md#who-may-change-the-outcome)): the script API (`host/modapi/attach.c`)
calls each hook at the frame's serial point, after the writes to actors, once for each listed actor its filter
matches (the first 32), with a budget of its own (1 ms a call), and the true or false it returns goes into the query's
table (the first mod in load order that answers for an actor wins), published for the next frame. A mod holds at most 8
answer hooks, every mod together 64, and a query's table at most 256 actors. Each query read:

| Query | Main function | Its answer, and the site |
|---|---|---|
| `QueryDeathIsDead` | `f_808541b0` | components `+0x1c0` (the death component), its flags `+0x20`: dead when `flags & 0xe` and `(flags & 0x6000) != 0x2000`; stored as a byte (`strb w21`) at `+0x74`, `x0` the node on every path there (put back at `+0x124` and `+0x13c` after the notifier). Its two other outputs (`+0x28`, `+0x30`: fields of the same flags) stay the game's. Without a death component the function answers false through the shared setter `f_80854960` and never reaches the store: not answered. Site `actors.answers.isDead` |
| `QueryLiftableIsThrownState` | `f_82a6b220` | the liftable component (components `+0x2c0`) active and its state 6; stored as a byte (`strb w19`) at `+0x8c`, `x0` the node (put back from `x20` at `+0x100` and `+0x118`). Without a liftable component the output stays the false it stored first. Site `actors.answers.isThrown` |
| `QueryLiftableIsPutState` | `f_82a6aeb0` | active and state 8 or 9 (putting away, put away); the answer in `w1` at `+0x40`, `x19` the node, where the three paths meet on the way to the shared setter (no liftable component: 0). Site `actors.answers.isPutAway` |

Read and not answered: `QueryActorLife` (`f_829cfbc0`) sets three outputs through shared setters (`f_80854e00`,
`f_8084fd40`) and works its ratio out from the component again, so no one store is its answer;
`QueryLiftableIsBindState` (`f_82a6a600`) stores false itself but answers true through the shared setter on another
path, so one site cannot answer both ways; `QueryIsPlayerChild` (`f_82a58470`) reads a game flag, not its actor. A
shared setter (`f_80854960`, every bool query's) is not a site: it would hit every query at once.

**What an answer changes**, and all it changes: the query's output, in the trees that ask it of that actor. What a tree
does next is its own. The first game run (2026-11-20, `tests/game-features/attach`) answered `isDead` true for a spawned
Octorok: the site was reached 9592 times with a table up and took the mod's answer in place of the game's 1199 times,
and the Octorok fought on. Its tree asks `QueryDeathIsDead` but does not die of a true by itself (what ends its life was not
read; the notes' expectation that a tree told it is dead plays its death was wrong for it). Answering
`isDead` is therefore no way to defeat an actor, and the docs promise none. While a hook answers, the hooking mod's own
log is told, with the site's counts (every `SITE_LOG_FRAMES` frames, when they changed), how often a tree asked the
query of an answered actor and took an answer not the game's: that line is what a test checks.

A tree that may act on it, as an example (UNCONFIRMED): the bomb's, `Item_Bomb.root.ainb`, asks `QueryDeathIsDead`
beside its own `OneShotDeathRequestDeath` and `ExecuteBarrelBombAI` (the notes' survey); whether a bomb answered dead
goes, or explodes, was not run. The notes' survey counts the trees that ask each query (70 `QueryDeathIsDead`, 6
`QueryLiftableIsThrownState`, 5 `QueryLiftableIsPutState`), not what they do with it.

**Unconfirmed**: that the answer stored is what the tree reads in the same update (the store is the query's output;
the notifier before it saw the game's value, as the lights' site's does); and what any other tree does with an answer
it did not expect (a pot answered thrown, a bomb answered put away).

## The sites

| Site | Function, form | What is done there |
|---|---|---|
| `rules.lifeHit` | `f_804bd8c0`, before `+0x438` (the damage's compare-and-swap) | the inline table rule `life_rules_hit`: for a write that lowers the life while a table is published, `w12` (the life to write) is what `hos_rules_life` answers for the component `x19`, the address `x13`, the life `w11`, the game's new life `w12` and the hit `x9` |
| `actors.update` | `f_82c3d740`, entry | a callback (off until watched): `x0`, the actor, added to a lock-free set |
| `actors.write` | `f_82c3d740`, entry, after `actors.update` | the inline table rule `actor_writes`: while a table of writes is published, `hos_actor_writes` makes the actor's (`x0`) write, if it has one ([above](#writes-to-actors)) |
| `actors.lights` | `f_82b03400` (`QueryShootableGetState`), before `+0xa4` (the store of its answer) | the inline table rule `actor_lights`: while lights are published, `w19` (the answer) is 2 for a lit actor's node ([above](#bombs)) |
| `rules.lifeInitMax`, `rules.lifeInit` | `f_808f8c50`, before `+0x19c` and `+0x35c` (the maximum's and the life's stores) | the inline table rules `spawn_rules_max`, `spawn_rules_life` over `rules.spawn`: `w8` the ruled maximum, then the life held to it ([above](#an-actors-life-at-spawn)) |
| `actors.bind` | `f_82c3d740`, entry, after `actors.write` | the inline table rule `actor_binds`: while binds or clears are asked, `hos_actor_binds` makes the actor's (`x0`) clear and bind of its model bind ([above](#attaching)) |
| `actors.answers.isDead` | `f_808541b0` (`QueryDeathIsDead`), before `+0x74` | the inline table rule `query_answer`: while a mod answers it, `w21` is the mod's answer for an actor it answered for, the game's for every other ([above](#answers)) |
| `actors.answers.isThrown` | `f_82a6b220` (`QueryLiftableIsThrownState`), before `+0x8c` | `query_answer` over its own table: `w19` |
| `actors.answers.isPutAway` | `f_82a6aeb0` (`QueryLiftableIsPutState`), before `+0x40` | `query_answer` over its own table: `w1`, the node in `x19` |

`rules.lifeHit` uses the same signature as the hook conversions' `player.lifeHit` (the Debug tab's), at the same
instruction: both run there, the mods' rule first (it comes first in the table, and several `before` sites at one
instruction run in the table's order). `actors.write` and `actors.bind` share `actors.update`'s signature and entry the
same way. All are `worker` sites: the job threads reach them, so nothing there takes a lock or calls script; those that
change the game's outcome are inline rules, as the [worker-outcome rule](hooks.md#who-may-change-the-outcome) asks.

### The rules and the Debug tab's Damage taken

The Debug tab's guard (`player.lifeHit`'s callback, `host/oot_sites.c` `hos_site_life_hit`) runs
after the rule, on the same write, and scales a hit itself (`host/oot_damage.c`: Half, Double, Quadruple; heart
protection keeps the life). It scales **the hit the rules made**: `hos_rules_life` keeps it in a per-thread record
(the component, the life, the game's hit, the ruled hit: whole, even when it was lethal), and the guard asks
`hos_rules_hit`, which gives it once for that same write and the game's `x9` otherwise. So the two compose as the
mods' doc says: the rules, then the Debug tab's scale, then heart protection; a failed swap goes through both again
with the same result. A ruled hit of 0 leaves the life as it was, and the guard (which acts only on a write that lowers
the life) does nothing. `tests/test_rules_debug_damage.py` checks the two together, as the lift emits them.

## The damage rules (`host/game/rules.c`)

The inline template ([hooks.md](hooks.md#inline-data-rules)) first tests that the write lowers the life (`w12 < w11`,
as the Debug tab's guard does): every actor's life is written every frame, a hit of 0 most frames, so that compare is
all most writes cost. A lowering write then loads the table's pointer (relaxed); only with a table published does it
count itself a reader and call `hos_rules_life`. That checks the write is the component's life (the address), reads the
type (an unreadable one leaves the write as the game had it: never taken for another actor), tells Link (the
component's class and the name `Player`) from the rest, and reads the source bit and the maximum;
`game_rules_life_apply` combines the rules ([rules.md](../../modding/rules.md#how-rules-combine)). A hit of 0 (the clamp of a
life above its maximum) is never changed. `tests/test_game_rules.py` checks it over made-up components built from the
offsets written out (so a wrong offset in `rules.h` fails), the template's C compiled as the lift emits it.

The script side (`host/modapi/rules.c`) keeps each running mod's rules (64 a mod, 1,024 in all), and after `update` and
the writes, when a rule was added or removed or a mod with rules went, makes the table in load order and publishes it.
No rule ever set: nothing published. The last rule gone: the table taken back (NULL).

`rules.rewards` (a reward per placement) is beside them in `host/modapi/rules.c`, over its own table and sites
([items.md](items.md#what-a-placement-gives)).

## The actor service (`host/game/actors.c`)

While a running mod holds `actors.read`, the site is on and each actor the game updates is added to one of two sets (a
compare-and-swap into an open-addressed table of 4,096; an actor added twice in a frame is one entry). At the acquire
phase the poll swaps the sets and reads the old one, and finds the actors it knows by address in a hash:

- a frame where no actor was updated (pause, loading, a menu) changes nothing;
- a frame whose set had no room for an actor (more than the set holds) removes none, so the list does not churn;
- an actor not seen for 3 frames that saw actors, or whose memory is no longer a GameActor, is **removed**;
- an actor seen for the first time is **spawned**, with a handle (its slot from 1, and a generation never given twice);
  past 1,024 the rest are left out (said once in the log), and the list keeps the ones it has;
- another actor at a known address ([above](#the-actors-gameactor-and-its-method)) is the old one removed and a new one
  spawned, with a new generation, so a handle or key never reaches another actor and a death is never carried over;
- each actor's type, position, life and maximum are read again; a life gone from above 0 to 0 **died**, once until it
  comes back above 0.

The events are kept until the list is whole, then fired: all `removed`, then all `spawned`, then all `died` (after the
items' events), so a listener asking `list()` or `info()` sees this frame's whole list. With no mod holding
`actors.read` the site is off, the list empty, nothing read.

Every pointer the walk takes from an actor (its components, its life component, the life's parameter, the resource and
its name) is offset with `game_peek_at` (`host/game/flags.c`), which refuses a sum that would wrap past 2^64. An actor
caught half built or half torn down has garbage there (`0xFFFFFFFFFFFFFFFF`, which crashed a spawner that read such a
record): its field is never read from where a wrapped address would land, and the actor is listed with no type and no
life (`tests/game_actors_test.c`). A type is a word of letters, digits and `_` or nothing.

### `list()` (`host/modapi/actors.c`)

The frame's snapshots of every actor are made at the first `list()` of the frame (and again after the poll), into one
array all mods read. A query (`ActorQuery`: `type`, `typePrefix`, `key`, `near`, `nearest`, `limit`) is answered in C over
it before any script object is made: the `limit` nearest by a heap of that size, the list's order between two as near.
The answer is kept for the frame by its fields (16 answers), and its number goes to the adapter (`lsapi_ctx.result_key`),
which keeps the frozen array it made of it in the mod's runtime (`MODRT_KEYED`, 8): the same array again for a call with
the same fields in the same frame, nothing made. Runtimes share no objects, so each mod makes its own array once a frame.
In the C harness with 500 actors (`tests/test_modrt.py check_actors_list`), a `list()` made into objects costs ~530 us;
`{ typePrefix: "Enemy_", near: { position, within: 25 }, nearest: true, limit: 32 }` ~46 us, and again in the frame <1 us.

## What a game run has to confirm

1. **Damage taken**: a mod with `rules.damageTaken.add({ scale: 0.5 })` (the damage-tuner example), hit by an enemy in
   Kokiri Forest: the hearts lost are half the game's (an Octorok's rock, a Deku Baba), and with the Debug tab's Damage
   taken at Half too, both apply (a quarter).
2. **Damage dealt**: `rules.damageDealt.add({ scale: 0 })`: Link's sword no longer lowers a Deku Baba's life
   (`actors.list()` shows its life unchanged). Then `{ scale: 2, where: { target: "<its type>" } }` with the type the
   list shows: that it is the type name the game uses (`Enemy_...`), and that a rule for another type does nothing to it.
3. **sourceKind**: `{ scale: 0, where: { sourceKind: "player" } }` on `damageDealt`: Link's hits do nothing, while an
   enemy hit by something else (a bomb flower) still loses life: that `+0x1370` bit 0 is "from Link" for the hit being
   written.
4. **The actor list**: the enemy-hud example in Kokiri Forest and in a dungeon room: the enemies there are listed with
   their health, the count per frame is steady while standing still, a defeated enemy fires `died` once and later
   `removed`, walking away does not make the list churn (or, if the game freezes far actors, how far), and enemies that
   respawn in a room come back as new actors.
5. **Parity (gates 2 and 5)**: with no script mod, the three sites cost what they say (a compare at each life write, a
   load more at a lowering one; a flag byte and a relaxed load at each actor's frame), the speed is inside the 2% band
   (the sites are reached once per actor per frame: measured with the `measure` skill), and no table is published and
   no actor read.
6. **Writes**: the pack-heal example in Kokiri Forest (two Deku Babas or Octoroks): defeat one, and the other's health
   (`actors.list()`) is back at its maximum the next frame and stays there (the game's own next life write does not undo
   it), and a hit after takes from the new health. A `setLife` on an actor mid-hit (the same frame) gives the written
   life minus the hit. `setPosition` on Link (`actors.list({ type: "Player" })`) moves him as the Debug tab's Mark and
   Return do; on an Octorok, whether it has a character controller (`true` or `false`), and if moved, that it stays.
   That a write to an actor frozen out of range is dropped after three frames (the log says so, once).
7. **Rotation**: the spin-lift example in Kokiri Forest's Octorok pond (or any Octorok): `info().rotation.yaw` of an
   Octorok facing +z reads 0, facing +x 90 (compare with Link's `player.state().facing` when he faces the same way), and
   the Octoroks within 12 m turn to face Link and stay so for at least a moment (their behaviour may turn them back:
   say whether it does). `setRotation` on Link (`list({ type: "Player" })`) turns him. On a pot: `setRotation` with
   `roll: 90` tips it over (its rigid body's transform).
8. **Scale**: a list in a room with a big and a small enemy of one kind, or Link (1, 1, 1): plausible values.
9. **Velocity and speed**: a thrown pot's or bomb's `velocity` while it flies (several m/s, downward `y` growing), 0 at
   rest; an Octorok walking: its `speed` (from its controller's body, or its main body) against how fast it moves on
   screen. spin-lift's throw flies higher than without the mod. `setVelocity({ x: 0, y: 8, z: 0 })` on a bomb on the
   ground hops it; on an Octorok: whether it moves at all (a character's velocity is set again by its behaviour).
10. **onGround**: Link (`list({ type: "Player" })`) `true` standing, `false` mid-jump and while falling.
11. **visible**: `setVisible(false)` on an Octorok hides it (and it still attacks); `true` shows it again; a bomb put
    back in the bag reads `visible` false while it stays listed.
12. **Lifting**: spin-lift's log while Link picks up a pot (`lifted`), throws it (`thrown`, with a velocity), lifts a
    second one and puts it down (`dropped`, `put`), and holds a bomb until it goes off (`dropped`, `fell`, or the bomb
    removed: say which); `lift` reads each state in between (carried while held).
13. **Bombs in the bag**: a bomb pulled, put away, pulled again: the events the list gives (the same key, or removed and
    spawned with a new key).
14. **Parity (gate 5)**: as 5; the new fields add bounded reads to the poll only while a mod holds `actors.read`, and no
    site.
15. **Link moved**: `player.setPosition` to a point a few metres ahead (Kokiri Forest) lands him there, as the Debug
    tab's Return does, and `player.state().position` shows it within two frames; to a point in the air, he falls.
16. **A bomb lit**: `actors.light` on a bomb on the ground (a `Weapon_Bomb` from `actors.list`): its fuse lights, it
    counts down and goes off as a lit bomb does; on a bomb in Link's hand; and that 4 frames of the answer are enough
    (and not too many: one light, one blast).
17. **Each hit**: a mod logging `actors.damaged` in a fight with a Deku Baba: one event per hit Link deals (the amount
    the sword's, `sourceKind` `player`) and per hit he takes (an enemy's, `other`), none at a heal, none twice for one hit.
18. **actorLife**: `rules.actorLife.add({ scale: 2, where: { target: "Enemy_Octorok" } })` before entering a map with
    Octoroks: `actors.list` shows their `maxLife` doubled and their `life` full; other actors unchanged; Link unchanged.
19. **Spawning** (seen once: the 2026-11-20 run of `tests/game-features/attach` spawned a pot and an Octorok with
    `actors.spawn`; the octorok-ambush example itself has not run): the octorok-ambush example in Kokiri Forest. Three
    seconds after the map is entered an Octorok appears 6 m from Link (`spawn: Enemy_Octorok is made at ...` in the
    log, its time in ms), facing him, behaves and can be hit and defeated as a placed one does; its Promise settles with
    a key `list({ key })` finds; a minute later it goes (`spawn: Enemy_Octorok is removed (as asked)`) with `removed`
    fired, and nothing is left (no invisible actor, no crash). Then: a type the game has no actor file for
    (`Enemy_Nothing`) settles with null and logs the request's end (given up, failed or 20 s), with no crash; a map
    change through a door while one stands deletes it at once (`play stopped`) and the next map has none; a mod turned
    off in the Mods tab, and a reload, take theirs; a spawn asked during the pause menu or a cutscene is made
    only after it; a defeated spawned enemy ends its slot as gone and is never deleted again; 16 Octoroks at once keep
    the frame rate; and with no mod spawning, parity gate 5 (the hook's one load in Link's update).
20. **Attaching** (the bind CONFIRMED made on 2026-11-20, nothing more: a spawned pot bound to Link's `Weapon_R` with
    0.2 m: "attached Pot to Player's Weapon_R: the game's bind made", then at once the pot died, 1,000,000,000 damage
    not Link's, a green rupee dropped and the game removed it, [above](#attaching); the first run before it refused every
    pot, the ModelBind's class misread): the pot-hat example in Kokiri Forest, and `tests/game-features/attach`, which
    now binds a Deku stick (`Weapon_DekuStick`, at the bone, `rotTrans`) and a pot 0.6 m from the bone (`trans`), each on
    `Weapon_R`, `Head`, `Spine_2` and `Root` in turn (real bones of Link's child model). Which bone each child follows
    (the mod logs "the <file> followed Link's <bone>"), and how far and how high above his feet it is when it does not
    (the test's failure says), are what to confirm; a child that dies says so ("it died", and the host's "an attachment
    ended (the child died: ...)"). A pot half a metre from `Head` goes on his head 2 s after the map is entered (pot-hat)
    and follows him as he runs, jumps and turns, and lasts (say whether it broke, and which way `y` is from his head);
    `mode` `trans` keeps the pot's own turn and `rotTrans` turns it with him; it falls off when he is hurt (detach) and
    then stays, under its own physics; Link lifting the hat pot takes it (the game's bind replaces the mod's:
    `attached()` false, no crash); attaching a pot Link carries is refused; an Octorok attached to Link: what its own
    behaviour does while bound; a map change, a defeated parent and a mod turned off each end it with no crash and
    nothing left bound; and with nothing attached, parity gate 5 (the site's one load at each actor's update).
21. **Answers** (the site CONFIRMED for an Octorok's `isDead` on 2026-11-20: reached, and the mod's answer taken in
    place of the game's; the Octorok did not die of it, as answering promises nothing more): the keese-ko example near
    Keese, and `tests/game-features/attach`'s Octorok. The mod's log says its trees took an answer not the game's (a
    count above 0); what a Keese does with it (say it); with the hook off, the count stops rising. `isThrown` true for a pot on the
    ground, and `isPutAway` true for a bomb on the ground: what each one's tree does (say it). A hook that throws or
    loops: no answer, a fault, no stall of the frame beyond its 1 ms. With no hook, parity gate 5 (each query's one
    load).
