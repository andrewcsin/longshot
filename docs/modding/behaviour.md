# Behaviour: scripted components and behaviour trees

Two ways to give actors a behaviour of your own:

- a **scripted component** (`longshot/behaviour`): TypeScript callbacks for each actor of a type, with a state of its
  own, fed by the actors' events and the frame's snapshot, and writing through [`actors.write`](actors.md#writes);
- a **behaviour tree** of your own (`content.tree`): a copy of one of the game's trees with its values and links changed,
  for one of your [new actors](content.md#components).

For contributors, how both are built and what is known of the game's side: [actor-components.md](../dev/reference/actor-components.md)
and [behaviour-trees.md](../dev/reference/behaviour-trees.md). The examples: [custom-enemy](../../modapi/examples/custom-enemy)
and [magic-item](../../modapi/examples/magic-item).

> **Preview.** Built from the game's files and checked in the fake game and Longshot's own runtime; not yet played with.

## Scripted components

```ts
import { attach, component } from "longshot/behaviour";
import player from "longshot/player";

export default component("mymod.Flee", {
  rate: "frame",                                   // onUpdate every frame (or n times a second; 10 when left out)
  state: () => ({ max: 0, left: 0 }),              // each actor's own, kept by its key
  onSpawn(a, s) { s.max = a.maxLife ?? 0; },
  onDamaged(a, s, hit) { if (hit.life * 2 < s.max) s.left = 3; },
  onUpdate(a, s, dt) {
    if ((s.left -= dt) <= 0) return;
    const link = player.state()?.position, at = a.position;
    if (link && at) a.actor.setVelocity({ x: at.x - link.x, y: 0, z: at.z - link.z });
  },
  onDied(a, s) {},
  onLifted(a, s) {},
  onRemoved(a, s) {},                              // the last call with its state, dropped after
});
```

**Declaring.** `component(name, def)` declares one of the mod's components, once, by a name of parts between `.`
(`"mymod.Flee"`). Declare them in the entry (or a file it imports): a file of the mod that `export default`s one is the
usual way. At most 64 a mod.

**Attaching.** A component runs for the actors of the types it is attached to:

- **a new actor of the mod's**: `content.actor({ ..., scripts: ["mymod.Flee"] })` in the content module. It is attached
  when the entry declares the component;
- **a game's type**: `attach("Enemy_Octorok", flee)` (or the component's name). It returns `{ off() }`, which detaches it
  and drops its states.

The actors there when it is attached get `onSpawn` then; those that appear later, at their first frame.

**The callbacks** are given the actor (`a`: its snapshot this frame for `onSpawn` and `onUpdate`, with `position`,
`life`, `maxLife`...; the event for the others: every one has `actor`, `key` and `type`), its state (`s`) and:

| Callback | When | Also given |
|---|---|---|
| `onSpawn` | the actor appears (or is there at the attach) | |
| `onUpdate` | at the component's `rate`, from the frame's snapshot (`actors.list({ type })`, made once a frame) | `dt`: seconds since its last call |
| `onDamaged` | it was hit (after the mods' [damage rules](rules.md)) | the hit: `amount`, the `life` left |
| `onDied` | its life went to 0 | |
| `onLifted` | it was picked up | |
| `onRemoved` | it is gone | |

In one frame the events come in the actors' order: removed, spawned, died, lifted, damaged ([actors.md](actors.md#events)):
a lethal hit's `onDied` comes before its `onDamaged`.

**State** is the mod runtime's, by the actor's key: made by `state()` at its first callback (`{}` without one), dropped
when the actor is removed or the component detached. `stateFor(key, name)` reads one; `stats()` says what the module holds.

**Writes** are [`actors.write`](actors.md#writes)'s (`a.actor.setVelocity(...)`, `setLife`, `setPosition`...), with its
permission and its limits.

**Cost and limits.** Nothing is listened to until a component is attached (a mod that only declares components costs
nothing), and only the attached types' events are told to the mod. Every callback runs in the mod's own time, under its
[budget](scripting.md): an `onUpdate` that runs too long is the mod's fault, as any callback's. At most 256 actors have
components a mod (the others get none; `stats().dropped` counts them), 64 types, 16 components a type, and 512
`onUpdate` calls a frame (past that, the actors that waited longest go first; `dt` says how long). A throw in one
callback does not stop the others of that frame; it is counted as one fault.

**Permissions**: `actors.read` (the events and the snapshot), `actors.write` for writes; `content.add` for `scripts` on
new actors (the content module's).

**Testing**: the fake game runs the same module. `game.setActor`, `game.damage`, `game.removeActor` and a `lift`
change drive the callbacks; `game.actorWrites` shows the writes. A new actor's scripts are attached by its game name
from `game.content` ([custom-enemy's tests](../../modapi/examples/custom-enemy/test/custom-enemy.test.ts)).

## Trees

An actor's behaviour is the game's behaviour trees (AINB files): its components name them (the `BSA` component's
`ActionSlotMainAin` is its main one). A new actor can have its own: a copy of one of the trees of the pack it copies,
with values and links changed.

```ts
import { actor, tree } from "longshot/content";

const brave = tree({
  id: "BraveAction",
  from: "AI/Enemy_Octorok.action.root.ainb",       // a tree of the copied actor's pack
  patch: [
    { op: "param", node: 3, name: "<a parameter>", value: 2.5 },       // a node's own parameter
    { op: "input", node: "<a node's name>", name: "<an input>", value: [0, 1, 0] },   // an input's value
    { op: "blackboard", name: "<an entry>", value: true },              // a blackboard default
    { op: "link", node: 0, link: 1, to: 4 },                            // node 0's second child is node 4
  ],
});
actor({ id: "Brave", from: "Enemy_Octorok", components: { BSA: { ActionSlotMainAin: brave } } });
```

- **`from`**: `AI/<name>.<kind>.ainb`, a tree of the pack of the actor that uses it. The result is the tree's name
  (`M1a2b3c4d_BraveAction.action.root`); a component's value that is that name becomes the reference the game reads, and
  the copy goes into that actor's pack.
- **A node** is its index, or its name when one node has it. A tree's nodes and parameters are the player's game's: the
  repository holds none of them, so read your own tree's (its JSON: [behaviour-trees.md](../dev/reference/behaviour-trees.md)).
- **What a change can do**: a value (int, bool, float, string, `[x, y, z]`) where the tree has a constant; a link to
  another node. **Refused** (and the actor not added; the log says why): a parameter bound to the blackboard or an
  expression, an input another node feeds, a link past the node's children, a value of another type.
- **What it cannot**: add nodes, links or parameters, rewire data, or make new kinds of nodes: a tree is the game's own
  nodes, each a class of the game's code. A tree node cannot call a mod's script either: the game has no node that calls
  something by name ([what would be needed](../dev/reference/behaviour-trees.md#calling-a-mods-code-from-a-tree)),
  so the two ways meet in the actor (a component's writes, a tree's values), not in the tree.

At most 256 changes a tree. The fake game makes the tree's files (`game.content.outputs["trees/<name>.json"]`) but has
no tree to apply them to: the game applies them on the player's PC.
