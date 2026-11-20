# Actors and damage: the game's side, and the services on it

How this game keeps its live actors, where it writes an actor's life when it is hit, what Longshot can see there, and
what the actor service and the damage rules built on that do. For contributors; mod authors want
[Actors](../../modding/actors.md) and [Rules](../../modding/rules.md). This is the research behind the Modding API plan's M7 pieces
for data rules and actors (the spec's 8.2, 9.3 and 18, the enemy editor), done as [items.md](items.md) was for items:
read from the game's code and lifted C on a PC that has the dump, and from Longshot's own code that already touches
actors (the Debug tab's Damage taken and heart protection, Link's update). **Nothing here has been run in the game**;
what a run has to confirm is listed [at the end](#what-a-game-run-has-to-confirm).

The code: `host/game/rules.c` and `host/game/actors.c` (the game's side), `host/modapi/rules.c` and
`host/modapi/actors.c` (the `longshot/rules` and `longshot/actors` modules), two sites in `game/<build>/sites.toml`
(`rules.lifeHit`, `actors.update`).

## The answer, short

| Question | Answer | Confidence |
|---|---|---|
| Is there one place where an actor's life is lowered by a hit? | **Yes, for every GameActor**: the first compare-and-swap of `f_804bd8c0`, the life component's apply of the frame's hits. The Debug tab's Damage taken has scaled Link's hits there for years | High for Link (tested in the game by that feature); medium-high for the other actors (the code is GameActor's, shared; not run) |
| Is the hit's size there? | **Yes**: at that write `x9` is the hit, `max(raw, 0)` (`bic w9, w9, w9, asr #31` at `+0x3fc`); the game's new life is `min(life - hit, max)`, 0 when below | High (the Debug tab relies on it) |
| Is the hit actor's type there? | **Yes, by name**: the life component's resource record (`+0x10`) holds the actor's name inline at `+0x58` (`Player` for Link) | High for Link (Longshot's player check reads it); medium for the others' names being their actor names (`Enemy_Octorok`) |
| Is the source (who hit) there? | **Its kind**: bit 0 of the life component's byte `+0x1370`, set from the hits registered this frame (`bfxil` at `+0xa54`, on the path that registers them, before the write). After the write the apply copies it to `+0x18b8` (`ldrb w8, [x21]; strb w8, [x21, #0x548]` at `+0x1188`, `x21` the component plus `0x1370`), the byte `QueryGetLastInternalDamageIsDamagedFromPlayer` reads: at the write `+0x18b8` still holds the last hit's. **Which actor hit was not found** (it is behind the "external damage calculator"'s last-attacker record, an actor link not resolved here) | Medium for `+0x1370` meaning "from Link" (read from the code, not run); none for the attacker's type |
| Damage type (sword, fire, bomb)? | A bitmask at `+0x1320` (`QueryGetLastDamageTypeFromExternalDamageCalculator` tests bit *n* of it), but the names of the bits are in the game's data, not read | Low; **not offered** |
| How does the game keep its live actors? | Every actor here is a **GameActor** (the class the game registers by that name, Link's too). Its list was not found; each frame the game calls GameActor's method `f_82c3d740` per actor, on its job threads | High for the class and the method's callers being GameActors; medium for "called once a frame for every live actor" |
| Type, position, health of an actor? | Type: its life component's resource name (above). Position: the floats at `+0x31c` (Link's are read there by `host/game/player.c`). Life and maximum: the life component's `+0x1c10` and `+0x1c18`, each a pointer to a parameter whose value is at `+8` (the event query `QueryActorLife` reads exactly these) | High for life (`QueryActorLife`); high for Link's position, medium for the others' |
| A creation serial, to tell a new actor at an old one's address? | **Not found** in GameActor's creator (`f_80ad3230`); the service uses the actor's components and life component, its type and its life instead (below) | — |
| Spawning? | The class registry and the event actions that create actors were found (below); a safe way for host code to create one was **not** built | Found, not built |
| A safe point to write an actor's life or position? | **Not found.** Actors are updated on the job threads through the acquire phase; a write from the main thread there races the actor's own update | So `actors.write` is not offered |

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

### The actors: GameActor and its method

- **No list found.** `"ActorMgr"`, `"ActorList"` and `createActorAndConnectSync` are named in the code, but which object
  holds the live actors and in what order was not traced to the end. The service does not need it: every GameActor's
  frame calls `f_82c3d740` (above), so a hook at its entry sees each live actor that the game updates.
- **Each frame?** `f_82c3d740` applies the frame's hits through `f_804bd8c0`, which clears and recomputes its
  per-frame fields first (`str wzr, [x0, #0x1c20]`, its flags cleared with `ldclr`): a once-a-frame method. Whether the
  game skips actors far from Link (frozen out of range) was not read: the service treats an actor not updated for three
  frames that updated others as gone, and says so.
- **What is read.** The type from the life component's resource (`+0x10`, its name at `+0x58`: a word of letters, digits
  and `_`, as the game names actors; anything else is "not readable"), the position from `+0x31c` (three floats in
  metres, finite and within 1e6), life and maximum from the life component. All through bounded reads
  (`game_peek`), at the acquire phase, while the job threads may be updating or deleting actors: a deleted actor's
  memory may be read, which is never a crash and at worst a value one frame late; an actor whose memory no longer holds
  GameActor's vtable is removed at once.
- **A new actor at an old address.** GameActor's creator keeps no serial the service could find, so another actor in a
  deleted one's memory is told by what changed: its components or its life component at other addresses (the game makes
  them with each actor), another type, a type readable for the first time, or a dead actor alive again (a reused one of
  the same type, or one the game revived: a new actor either way). What none of these tells (the same type, its
  components at the same addresses, not dead) is taken for the same actor: a run says how often that happens.

### Spawning: what exists

`ExecuteGenericRequestCreateActor`, `OneShotActorHolderTryRequestCreateActor` and
`OneShotActorHolderTryRequestCreateActorWithActorFileName` are event actions that create actors, as
`OneShotAddOrRemovePouchContent` gives items (which the item service calls with `game_call`). One of them is the likely
way to `actors.spawn(type, position)` (the spec's 18, with a cap). Their parameters were not read, and creating actors
from the acquire phase while the placement threads run was not looked at, so it is **not built**. Removing an actor
(`OneShotGenericDeleteThisActor`, `f_80c906f0`'s execute) is in the same state.

### Life writes from a mod: why not yet

`OneShotLifeSetOwnLife` (`f_82907fc0`) sets an actor's life through the life component's virtual method at slot 18
(`+0x90`), with a small record (the life, and -1s). That is a game-sanctioned way to set a life; calling it from the
acquire phase would race the actor's own update on its job thread, as a write of the field would. A safe point (a site
in the actor's own update, as Link's writes would need) is the open question, so `actors.write` and `setLife` /
`setPosition` are left out until one is found.

## The sites

| Site | Function, form | What is done there |
|---|---|---|
| `rules.lifeHit` | `f_804bd8c0`, before `+0x438` (the damage's compare-and-swap) | the inline table rule `life_rules_hit`: for a write that lowers the life while a table is published, `w12` (the life to write) is what `hos_rules_life` answers for the component `x19`, the address `x13`, the life `w11`, the game's new life `w12` and the hit `x9` |
| `actors.update` | `f_82c3d740`, entry | a callback (off until watched): `x0`, the actor, added to a lock-free set |

`rules.lifeHit` uses the same signature as the hook conversions' `player.lifeHit` (the Debug tab's), at the same
instruction: both run there, the mods' rule first (it comes first in the table, and several `before` sites at one
instruction run in the table's order). Both are `worker` sites: the job threads reach them, so nothing
there takes a lock or calls script.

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

`rules.rewards` (a reward per placement) waits for the game's own placement of a chest's reward, which the items
research did not find ([items.md](items.md)): it is documented as later, not built.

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
5. **Parity (gates 2 and 5)**: with no script mod, the two sites cost what they say (a compare at each life write, a
   load more at a lowering one; a flag byte at each actor's frame), the speed is inside the 2% band (both sites are
   reached once per actor per frame: measured with the `measure` skill), and no table is published and no actor read.
