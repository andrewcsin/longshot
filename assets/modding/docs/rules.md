# Rules

A **data rule** changes something the game does on its own threads, where no script may run (the spec's 8.2): the
damage a hit does, and what a placement (a chest) gives. A rule is a value, set ahead of time: the game applies it itself, in C, at every hit it
matches, and no code of your mod runs then. This is how a mod changes a hot path: never a callback per hit.

```ts
import { damageTaken, damageDealt } from "longshot/rules";

damageTaken.add({ scale: 0.5 });                                                // Link takes half
damageDealt.add({ scale: 2, where: { sourceKind: "player" } });                 // and deals double
damageDealt.add({ scale: 0.5, where: { target: "Enemy_Octorok" } });           // Octoroks take half
const cap = damageTaken.add({ max: 8, where: { damage: { min: 9 } } });         // no hit above two hearts
cap.remove();                                                                   // ...until it is removed
```

Rules need the permission `state.write` (they change the game, so the manifest says `"multiplayer": "all"` or
`"host"`), and `has("rules.damageTaken.add")` says whether this game build has them. The [damage-tuner](../examples/damage-tuner) example sets its rules from its declared
settings.

## The two sides

| | Its hits | Where the game applies it |
|---|---|---|
| `rules.damageTaken` | Link's: every hit that lowers his life | where the game writes his life, as the Debug tab's Damage taken, which scales the hit the mods' rules made (Half of a hit a rule halved is a quarter), and its heart protection last |
| `rules.damageDealt` | every other actor's: an enemy, a boss, a character with health | the same place, for that actor |

Each has one function, `add(rule)`, which returns a `Rule`. A `Rule` is a handle: `remove()` takes it out (it returns
false when it was already removed), and so does the end of a `using` block. A mod has at most 64 rules at once.

## A rule

| Field | | |
|---|---|---|
| `scale` | 0 to 1000 | multiplies the hit (0.5 halves it, 0 makes it nothing) |
| `add` | -1000 to 1000 quarter hearts | added after the scales (negative takes off) |
| `min`, `max` | 0 to 1000 quarter hearts | the hit is at least `min` and at most `max` |
| `where.target` | an actor's type | only hits on that type (`Enemy_Octorok`; the types `longshot/actors` shows). Link is `Player`. Its type, not its `file`: a rule is applied where the game writes a life, which has the actor's life component and not the actor, so actors that share life parameters (`NpcCommon`) are told apart by none |
| `where.sourceKind` | `"player"` or `"other"` | only hits Link deals, or only the others (read from the game's code, **not confirmed by a run yet**: [docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md)) |
| `where.damage` | `{ min?, max? }` | only hits of that size, the game's own, before any rule changed them |

Every field may be left out, and every field of `where` given must hold for a hit to be changed. A rule is checked when
it is added: a value out of range is an `ArgumentError`, and so is a field the API does not have. Rules are data only:
nothing in a rule is called.

## How rules combine

The rules of every running mod that match a hit apply together, always the same way:

1. **Scale**: the hit is multiplied by every matching rule's `scale`, in the mods' load order, then the order each mod
   added them (multiplying is the same in any order; the order is written down so that nothing depends on luck), and
   rounded to the nearest quarter heart (a half rounds up: a quarter-heart hit halved still hurts).
2. **Add**: every matching `add` is added.
3. **Clamp**: the hit is at least the largest `min` and at most the smallest `max`; when the two cross, the `max`
   wins. A hit is never below 0: a rule never heals.
4. The life written is the life before minus that hit, at least 0 and at most the actor's maximum.

A write that does not lower a life (a heal) is never changed, nor a hit of 0 (the game lowering a life that is above its
maximum to it). A rule that matches nothing changes nothing.

## When a rule applies

A rule added (or removed) during a frame reaches the game at that frame's serial point, after `update` and the writes:
the hits of the next frame see it. A mod that stops takes its rules with it from the next frame. While no mod has a
rule, the place costs a compare at each life write (the game writes every actor's life each frame) and a load more at
one that lowers a life.

## Testing rules

The fake game deals hits as the game does: `game.damage({ target, hit, sourceKind })` applies the rules the game was
last given and writes the life (`target` is `"Player"` for Link, or an actor a test placed with `game.setActor`).
`game.rules` is that table, `game.rulesPublished` how many times it changed.

```js
"Link takes half from the next frame": async (game, assert) => {
  game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
  await game.frames(1);
  assert.deepEqual(game.damage({ hit: 4 }), { life: 10, hit: 2 });
},
```

## An actor's health at spawn: `actorLife`

`actorLife.add({ scale?, add?, min?, max?, where?: { target? } })` changes the **maximum life** the game gives an actor
when it sets it up (as it is created, and when the game resets its health); its life follows, so one that starts at full
health starts at the new maximum, and one its placement gives less keeps it (held to the new maximum). The rules
combine as the damage rules do ([How rules combine](#how-rules-combine)), the result at least 1. Link is never changed
(his health is his save's). A rule applies to actors made after it reaches the game: re-enter the map for the ones
there now, or set theirs with `setLife` of [longshot/actors](actors.md#writes).

```js
import { actorLife } from "longshot/rules";
actorLife.add({ scale: 2, where: { target: "Enemy_Octorok" } });   // Octoroks with twice the health
```

In the fake game, `game.spawnMaxLife(type, maxLife)` is the maximum an actor of that type gets now. Where the game sets
it, and how sure that is: [docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md#an-actors-life-at-spawn).

## Rewards

`rules.rewards` says what a placement gives, for randomizers: a chest's item, by the place's `location`, as
`items.checked` names it (`map/id`; the id alone works too, and the map is not compared: the placement id names the
place).

```ts
import { rewards } from "longshot/rules";

rewards.add({ where: { location: "KokiriForest/00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } });
```

| | |
|---|---|
| What changes | the placement's drop: the item actor the game makes for it (its model, and what reaches the pouch), as if the map had named that item. The count is the item's own (`give` names an item, not a count) |
| When | where the game sets up the drop, as the placement's actor is created: a reward reaches the game at the frame's serial point, and applies to the drops set up after that. A chest already there keeps its item until its map is loaded again, so a mod adds its rewards at its start, before Link enters the map |
| Who | one mod at a time: the first reward takes the claim `items.rewards` (another mod's call is refused with ClaimError naming the holder), the last one removed gives it back, and the claim goes with the mod. A manifest that lists `items.rewards` in its `claims` is kept from loading beside another that does |
| Limits | `state.write`; at most 4,096 rewards a mod; a later reward for the same place wins; a place the save does not keep by id (a drop nothing remembers) is never matched |

**What an event gives** (an NPC's gift, a minigame's prize, a song taught, a shop's or a business scrub's sale) is a
reward too, by the item the game would give instead of a place:

```ts
rewards.add({ where: { gives: "Item_Melody_SariaSong", map: "LostWoods" }, give: { item: "Item_Hookshot" } });
rewards.add({ where: { gives: "Item_Bottle_Empty", giver: "00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } });
```

It applies where the event's action gives the item, each time it does: the new item reaches the pouch (its category
follows), while the event's text and the item it shows stay the game's. `map` narrows it to one map, `giver` to one
giver's placement id (an NPC whose own tree gives, as a shopkeeper; an event flow's gifts are given by the game's system
actor and match no giver). A giver's reward wins over a map's, a map's over one for any map. Shops' prices and cows'
milk (poured into a bottle, not given) are not covered.

Each `add` returns a `Rule`, removed as the damage rules are. In the fake game, `game.dropFor(location, item)` is what
a placement whose own drop is `item` gives now (the rewards of the last frame's table), `game.giftFor(item, { map,
giver })` what an event's give of `item` gives, and `game.rewards` the drops' table.
The [chest-swap](../examples/chest-swap) example gives two chests other items. Where the game sets up a drop, and
how sure each part is: [docs/dev/reference/items.md](../../../docs/dev/reference/items.md#what-a-placement-gives).

## Skips

`rules.skips` skips one-shot events (cutscenes) by the event's name, as the Insert menu's Skip opening skips the
opening, for randomizers and speedrun mods:

```ts
import { skips } from "longshot/rules";

skips.add({ event: "Opening_Introduction" });
```

| | |
|---|---|
| What changes | while the latest event a sequence asked for is one a mod skips, none of its timelines start and the event's script is told it was skipped: it takes its own branch for a skip (what the player's skip would set, where it would leave Link) |
| When | from the frame after `add` (the skips reach the game at the frame's serial point); an event is armed by its request, and the arm goes at the next request of another name or once no event plays |
| Who | any mod with `state.write`; several mods' skips add up; at most 64 a mod |
| Not safe for | an event with no branch for a skip: the game may wait for a timeline that never starts. Skip only events a run has shown to end cleanly, and log the names: the game's log says each time an event a mod skips is asked for |

In the fake game, `game.requestEvent(name)` answers `"skipped"` or `"played"` by the skips of the last frame's table,
and `game.skips` lists them. Where the sites are and what a run has to confirm:
[docs/dev/reference/hooks.md](../../../docs/dev/reference/hooks.md) (the opening sites) and host/game/skips.h.

## Not yet

- **`where.source`**, the attacker's type ("damage from Octoroks"): the game keeps who hit behind a link the host does
  not resolve yet. It will be a field of `where` when it is.
- An actor's health beyond its maximum at set-up (`actorLife`'s `where` by more than the type: a map, a placement).
- **A reward's count**, a shop's price, a cow's milk.
- Rules for other things than damage come as their places are found, each as a value the game applies.
