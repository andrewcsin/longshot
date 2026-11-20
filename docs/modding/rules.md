# Rules

A **data rule** changes something the game does on its own threads, where no script may run (the spec's 8.2): the
damage a hit does, first. A rule is a value, set ahead of time: the game applies it itself, in C, at every hit it
matches, and no code of your mod runs then. This is how a mod changes a hot path: never a callback per hit.

```ts
import { damageTaken, damageDealt } from "longshot/rules";

damageTaken.add({ scale: 0.5 });                                                // Link takes half
damageDealt.add({ scale: 2, where: { sourceKind: "player" } });                 // and deals double
damageDealt.add({ scale: 0.5, where: { target: "Enemy_Octorok" } });           // Octoroks take half
const cap = damageTaken.add({ max: 8, where: { damage: { min: 9 } } });         // no hit above two hearts
cap.remove();                                                                   // ...until it is removed
```

Rules need the permission `state.write` (they change the game), and `has("rules.damageTaken.add")` says whether this
game build has them. The [damage-tuner](../../modapi/examples/damage-tuner) example sets its rules from its declared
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
| `where.target` | an actor's type | only hits on that type (`Enemy_Octorok`; the types `longshot/actors` shows). Link is `Player` |
| `where.sourceKind` | `"player"` or `"other"` | only hits Link deals, or only the others (read from the game's code, **not confirmed by a run yet**: [docs/dev/reference/actors.md](../dev/reference/actors.md)) |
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

## Not yet

- **`where.source`**, the attacker's type ("damage from Octoroks"): the game keeps who hit behind a link the host does
  not resolve yet. It will be a field of `where` when it is.
- **`rules.rewards`** (a chest's reward) and **`actorLife`** (an actor's health when it spawns, the spec's 18): their
  places in the game were not found yet.
- Rules for other things than damage come as their places are found, each as a value the game applies.
