# Actors and damage: the game's side, and the services on it

How this game keeps its live actors, where it writes an actor's life when it is hit, what Longshot can see there, and
what the actor service and the damage rules built on that do. For contributors; mod authors want
[Actors](modding/actors.md) and [Rules](modding/rules.md). This is the research behind the Modding API plan's M7 pieces
for data rules and actors (the spec's 8.2, 9.3 and 18, the enemy editor), done as [items.md](items.md) was for items:
read from the game's code and lifted C on a PC that has the dump, and from Longshot's own code that already touches
actors (the Debug tab's Damage taken and heart protection, Link's update). **Nothing here has been run in the game**;
what a run has to confirm is listed [at the end](#what-a-game-run-has-to-confirm).

The code: `host/game/rules.c` and `host/game/actors.c` (the game's side), `host/modapi/rules.c` and
`host/modapi/actors.c` (the `longshot/rules` and `longshot/actors` modules), three sites in `game/<build>/sites.toml`
(`rules.lifeHit`, `rules.lifeWrite`, `actors.update`).

## The answer, short

| Question | Answer | Confidence |
|---|---|---|
| Is there one place where an actor's life is lowered by a hit? | **Yes, for every GameActor**: `f_804bd8c0`, the life component's apply of a hit, writes the life with one of two compare-and-swaps. The Debug tab's Damage taken has scaled Link's hits there for years | High for Link (tested in the game by that feature); medium-high for the other actors (the code is GameActor's, shared; not run) |
| Is the hit's size there? | **Yes**: at the first write `x9` is the whole hit before the game clamped the life at 0; at the second the difference is | High (the Debug tab relies on it) |
| Is the hit actor's type there? | **Yes, by name**: the life component's resource record (`+0x10`) holds the actor's name inline at `+0x58` (`Player` for Link) | High for Link (Longshot's player check reads it); medium for the others' names being their actor names (`Enemy_Octorok`) |
| Is the source (who hit) there? | **Its kind, perhaps**: a byte of the life component (`+0x18b8`, bit 0) is what the event query `QueryGetLastInternalDamageIsDamagedFromPlayer` reads. **Which actor hit was not found** (it is behind the "external damage calculator"'s last-attacker record, an actor link not resolved here) | Low for the byte being set before the write of the same hit; none for the attacker's type |
| Damage type (sword, fire, bomb)? | A bitmask at `+0x1320` (`QueryGetLastDamageTypeFromExternalDamageCalculator` tests bit *n* of it), but the names of the bits are in the game's data, not read | Low; **not offered** |
| How does the game keep its live actors? | Every actor here is a **GameActor** (the class the game registers by that name, Link's too). Its list was not found; each frame the game calls GameActor's method `f_82c3d740` per actor, on its job threads | High for the class and the method's callers being GameActors; medium for "called once a frame for every live actor" |
| Type, position, health of an actor? | Type: its life component's resource name (above). Position: the floats at `+0x31c` (Link's are read there by `host/game/player.c`). Life and maximum: the life component's `+0x1c10` and `+0x1c18`, each a pointer to a parameter whose value is at `+8` (the event query `QueryActorLife` reads exactly these) | High for life (`QueryActorLife`); high for Link's position, medium for the others' |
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
  **life component**; its class's vtable is `0x84b6c460` (`f_809c4880`, its destructor, stores it). So `f_804bd8c0` is
  the life component's apply of the hits of this frame, called by each actor's frame.
- **The writes.** The life is `[component+0x1c10]`'s `+8`, its maximum `[component+0x1c18]`'s `+8`: the event query
  `QueryActorLife` (its execute `f_829cfbc0`) reads both there, and divides one by the other for its ratio. `f_804bd8c0`
  computes the new life as `min(life - hit, max)`, 0 when below, and writes it with `cas w11, w12, [x13]` at `+0x438`
  (the hit in `x9`: `[+0x1350] + [+0x228]`, the hit record the component holds at `+0x220` onwards); a second
  compare-and-swap at `+0x610` adds `w10` to the life (a change of another kind; a heal when positive). These are the two
  writes `nx2/oot_patches.py` `patch_life` guards for the Debug tab (and the hook conversions' `player.lifeHit` and
  `player.lifeWrite`, the same two places).
- **The source.** The component copies a "last internal damage" record (`+0x1360..+0x136c` into `+0x18a8..+0x18b4`) on
  one path of `f_804bd8c0`; `QueryGetLastInternalDamageIsDamagedFromPlayer` (`f_82a361a0`) reads bit 0 of `+0x18b8`
  beside it. Who sets that byte, and whether before the write of the same hit, was **not** traced: the rules read it at
  the write and say so (`sourceKind`, unconfirmed). The attacker itself is behind `QueryGetLastAttackerInfoFromExternalDamageCalculator`
  (`f_80d17100`), whose record is an actor link; resolving it at the write was not attempted, so a rule cannot name the
  attacker's type yet (`where.source` is left out of the API, not faked).
- **A heal or a kill.** Neither compare-and-swap knows why; the rules change only a write that lowers the life (the
  new life below the old), so a heal is never changed. A life written as 0 is a kill; the actor's death has its own
  component (`components[+0x1c0]`, read by `QueryDeathIsDead`), not used here.

### The actors: GameActor and its method

- **No list found.** `"ActorMgr"`, `"ActorList"` and `createActorAndConnectSync` are named in the code, but which object
  holds the live actors and in what order was not traced to the end. The service does not need it: every GameActor's
  frame calls `f_82c3d740` (above), so a hook at its entry sees each live actor that the game updates.
- **Each frame?** `f_82c3d740` clears and recomputes its component's per-frame fields first (`str wzr, [x0, #0x1c20]` in
  `f_804bd8c0`, its flags cleared with `ldclr`), which is what a once-a-frame method does. Whether the game skips actors
  far from Link (frozen out of range) was not read: the service treats an actor not updated for three frames that
  updated others as gone, and says so.
- **What is read.** The type from the life component's resource (`+0x10`, its name at `+0x58`: a word of letters, digits
  and `_`, as the game names actors; anything else is "not readable"), the position from `+0x31c` (three floats in
  metres, finite and within 1e6), life and maximum from the life component. All through bounded reads
  (`game_peek`), at the acquire phase, while the job threads may be updating or deleting actors: a deleted actor's
  memory may be read, which is never a crash and at worst a value one frame late; an actor whose memory no longer holds
  GameActor's vtable is removed at once.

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
| `rules.lifeHit` | `f_804bd8c0`, before `+0x438` (the first compare-and-swap) | the inline table rule `life_rules_hit`: while a table is published, `w12` (the life to write) is what `hos_rules_life` answers for the component `x19`, the address `x13`, the life `w11`, the game's new life `w12` and the hit `x9` |
| `rules.lifeWrite` | `f_804bd8c0`, before `+0x610` (the second) | the same with `life_rules`, the hit being the difference |
| `actors.update` | `f_82c3d740`, entry | a callback (off until watched): `x0`, the actor, added to a lock-free set |

The two rule sites use the same signatures as the hook conversions' `player.lifeHit` and `player.lifeWrite` (the
Debug tab's), at the same instructions: when both are in one table, the mods' rule runs first and the Debug tab's
scale and heart protection after it (protection wins). Today the Debug tab's is still the text patch `patch_life`, whose
guard lands between the rule's line and the compare-and-swap: the same order.

All three are `worker` sites: the job threads reach them, so nothing there takes a lock or calls script.

## The damage rules (`host/game/rules.c`)

The inline template ([hooks.md](hooks.md#inline-data-rules)) reads one table, `rules.life` (`host/game/sites.def`'s
`HOS_TABLE`), published by `game_rules_life_set`. Off is the template's relaxed load of the pointer and a predicted
branch; the reader count's two atomic adds happen only once a table is there, and a hit is rare next to everything else
the game does. On, `hos_rules_life` checks the write is the component's life (the address), tells Link (the component's
class and the name `Player`) from the rest, reads the type's hash, the source byte and the maximum, and
`game_rules_life_apply` combines the rules: [rules.md](modding/rules.md#how-rules-combine) says how, and
`tests/test_game_rules.py` checks it over made-up components, the template's C compiled as the lift emits it.

The script side (`host/modapi/rules.c`) keeps each running mod's rules (64 a mod, 1,024 in all), and after `update` and
the writes, when a rule was added or removed or a mod with rules went, makes the table in load order and publishes it.
No rule ever set: nothing published. The last rule gone: the table taken back (NULL), and the sites back to one load.

`rules.rewards` (a reward per placement) waits for the game's own placement of a chest's reward, which the items
research did not find ([items.md](items.md)): it is documented as later, not built.

## The actor service (`host/game/actors.c`)

While a running mod holds `actors.read`, the site is on and each actor the game updates is added to one of two sets (a
compare-and-swap into an open-addressed table; an actor added twice in a frame is one entry). At the acquire phase the
poll swaps the sets and reads the old one:

- a frame where no actor was updated (pause, loading, a menu) changes nothing;
- an actor not seen for 3 such frames, or whose memory is no longer a GameActor, is **removed**;
- an actor seen for the first time is **spawned**, with a handle (its slot from 1, and a generation never given twice);
- another actor at a known address (its type changed) is the old one removed and a new one spawned;
- each actor's type, position, life and maximum are read again; a life gone from above 0 to 0 **died**, once until it
  comes back above 0.

The events fire in that order (`removed`, `spawned`, `died`), after the items', and `list()` and `info()` read the list
for the rest of the frame. With no mod holding `actors.read` the site is off, the list empty, nothing read. At most
1,024 actors; more are said once in the log.

## What a game run has to confirm

1. **Damage taken**: a mod with `rules.damageTaken.add({ scale: 0.5 })` (the damage-tuner example), hit by an enemy in
   Kokiri Forest: the hearts lost are half the game's (an Octorok's rock, a Deku Baba), and with the Debug tab's Damage
   taken at Half too, both apply (a quarter).
2. **Damage dealt**: `rules.damageDealt.add({ scale: 0 })`: Link's sword no longer lowers a Deku Baba's life
   (`actors.list()` shows its life unchanged). Then `{ scale: 2, where: { target: "<its type>" } }` with the type the
   list shows: that it is the type name the game uses (`Enemy_...`), and that a rule for another type does nothing to it.
3. **sourceKind**: `{ scale: 0, where: { sourceKind: "player" } }` on `damageDealt`: Link's hits do nothing, while an
   enemy hit by something else (a bomb flower) still loses life. If the byte is not set before the write, this rule
   never or always applies: the field's doc says it is unconfirmed until this run.
4. **The actor list**: the enemy-hud example in Kokiri Forest and in a dungeon room: the enemies there are listed with
   their health, the count per frame is steady while standing still, a defeated enemy fires `died` once and later
   `removed`, and walking away does not make the list churn (or, if the game freezes far actors, how far).
5. **Parity (gates 2 and 5)**: with no script mod, the three sites cost what they say (a relaxed load and a branch at
   each life write, a flag byte at each actor's frame), the speed is inside the 2% band (the update site is reached once
   per actor per frame: measured with the `measure` skill), and no table is published and no actor read.
