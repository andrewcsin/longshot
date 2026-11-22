# Actors

The game's live actors (the spec's 9.3): Link, enemies, characters, objects with behaviour. `longshot/actors` gives a
frozen list of them each frame, a handle per actor, and events when one appears, goes, dies, or is lifted, thrown or
dropped. It needs the permission `actors.read` ("Can see the characters and enemies around you").

```ts
import { died, list, spawned } from "longshot/actors";
import { update } from "longshot/game";
import log from "longshot/log";

update.on(() => {
  for (const a of list({ type: "Enemy_Octorok" }))       // this frame's snapshots, frozen
    if (a.life !== null && a.life <= 2) log.info(`${a.key} is nearly done`);
});
spawned.on((e) => log.info(`an Octorok: ${e.key}`), { type: "Enemy_Octorok" });   // a filtered event
died.on((e) => log.info(`${e.type} defeated`));
```

The [enemy-hud](../../modapi/examples/enemy-hud) example lists the enemies around Link with their health on the HUD. A
label over an actor is `<World at={actor}>` ([Mods' UI](ui.md#world-labels-over-the-world)): it follows the actor each
frame and hides behind walls.

## What an actor is here

| `ActorInfo` field | |
|---|---|
| `actor` | the actor's handle (below) |
| `key` | a text naming this actor, the same in each of its snapshots and events and never another's: to keep things by actor |
| `type` | the game's own name for its kind: the name of its life parameters, `Player` for Link, `Enemy_Octorok`, `Pot` for every pot, `NpcCommon` for every character (an actor with no life component: its actor file's name); empty when it could not be read. Not always the name `spawn` takes: see [Spawning](#spawning) |
| `file` | the name of its actor file, `Obj_Pot_A_01`, `Enemy_Octorok`: what `spawn` takes to make another, and what tells apart the actors that share a type (each character, each kind of pot); empty when it could not be read |
| `frame` | the game frame of the snapshot |
| the fields below | what the game keeps of it, [each with its unit and how sure it is](#what-an-actor-reads) |

`list(filter?)` gives every live actor in the order they appeared, at most 1,024. The list is made once a frame, at the
frame's serial point after `update`: what it says is the actors as the game left them at the end of its last frame. A
snapshot never changes; ask again in a later frame.

A map holds hundreds of actors, and each one in the list is an object the script makes and frees. Say which you want,
and the host chooses them before any object is made:

| Field | Keeps |
|---|---|
| `type` | the actors of exactly this type (`"Enemy_Octorok"`) |
| `typePrefix` | the actors whose type starts with it (`"Enemy_"`: every enemy) |
| `file` | the actors of exactly this actor file (`"Obj_Pot_A_01"`), or `:id` for the mod's own |
| `key` | one actor, by its key |
| `near: { position, within }` | the actors within `within` metres of `position` (`player.state().position`, or an actor's); one whose position could not be read is never near |
| `nearest: true` | nearest to `near`'s point first (`near` must be given) |
| `limit` | at most this many, 1 to 1,024: the first in the list's order, or the nearest |

```js
const me = player.state()?.position;
const close = me ? list({ typePrefix: "Enemy_", near: { position: me, within: 25 }, nearest: true, limit: 32 }) : [];
```

Asked again in the same frame with the same fields, `list()` gives the same frozen array (`===`), made once: a HUD and
a `useGame` reading it in one frame pay for it once. Health is not one of the fields yet:
filter on `life` in the script, over the few the host kept.

### What an actor reads

Every field is read whole from the game's own memory and checked; one that cannot be read, or that this actor does not
have, is **null, never 0**. "Sure" says how the field was found: from the game's own code (the event queries that read
it), and whether a run in the game has confirmed it yet ([docs/dev/reference/actors.md](../dev/reference/actors.md#the-actors-other-fields)).

| Field | Unit | What it is | Null when | Sure |
|---|---|---|---|---|
| `position` | metres (`Vec3`) | where it is: the actor's own copy of its place, each frame | not readable | high (Link's tested; the others read the same way) |
| `life`, `maxLife` | quarter hearts | its health and most health (the life component's, as `QueryActorLife` reads them) | no life component | high |
| `rotation` | degrees (`Rotation`: `yaw`, `pitch`, `roll`) | which way it faces: made from the 3x3 rotation the game keeps beside its position ([Rotation](#rotation)) | not a rotation (a torn read) | high for the field (`QueryActorGetRotationFromActorLink`, `QueryActorGetForwardDir` read it); a run confirms the angles' signs |
| `scale` | 1 = its own size (`Vec3`) | its size along its own axes (`ExecuteActorChangeScale`'s field) | not readable | high for the field; read only |
| `velocity` | metres a second (`Vec3`) | its physics body's linear velocity (`QueryPhysicsGetActorVelocity`'s) | no physics body | medium-high (the field; metres a second is the setters' unit, `...Mps`) |
| `speed` | metres a second | the length of `velocity` | as `velocity` | as `velocity` |
| `onGround` | | its character controller stands on the ground (`QueryPhysicsCctIsOnGround`'s) | no character controller | medium |
| `visible` | | its model is shown (the flag `OneShotSetModelVisible` sets) | no model | medium (other things can hide a model too) |
| `lift` | `LiftState` | what it is doing as something liftable ([Lifting and throwing](#lifting-and-throwing)) | it cannot be lifted | medium-high (the game's queries name most states) |

Not offered yet, as nothing was found that is common to actors and reliable: an actor's behaviour state or AI node,
its target, its alertness, who lifted something. The [spin-lift](../../modapi/examples/spin-lift) example turns
Octoroks to face Link and logs what he lifts and throws.

### Rotation

The game keeps a rotation as a 3x3 matrix; `rotation` is that matrix as three angles in degrees, and `setRotation`
takes three angles and makes the matrix:

- `yaw` turns it about the world's up axis (y): **0 faces +z, 90 faces +x** (Link's `facing` in `player.state()` uses
  the same convention). To face a point: `Math.atan2(dx, dz) * 180 / Math.PI`.
- `pitch` tips its front up (positive) or down, from -90 to 90.
- `roll` turns it about its own front.

Yaw and roll read from -180 up to 180; straight up or down (pitch ±90) reads with roll 0. Writing yaw 400 reads back as
40.

## Scripted damage

`actor.damage(2, source.actor)` queues a native internal hit from the actor in `source`. The game applies
damage rules, health loss and death processing. `true` means accepted into the queue; use `damaged`, `died` and
snapshots to observe the outcome.
Keep defeated actors alive in the world so their death animation and drops can finish: do not call `remove` on a kill.

This first version provides direct damage, without a weapon collision, shield test or hit location. It requires
`actors.write` and feature `actors.damage`, accepts 1..65535 quarter hearts, and refuses Link, dead or unavailable
targets and calls outside play. Each hit consumes one of the shared 64 write requests per mod per frame, even when
several target the same actor. Unconsumed requests expire after three frames.

The source is required and can be any listed actor: a player, enemy, turret, trap or something else. It stays with the
queued request and is checked again when the hit is registered. The native record currently marks every scripted hit
as player damage and does not yet fill the game's external-attacker link, so actor-specific aggro, reactions and
`sourceKind` for a non-player source remain unverified.

## Handles

An `Actor` is a handle: an object with no data of its own, only methods. `actor.info()` gives its snapshot this frame,
or null once it is gone; `actor.alive()` says whether the game still has it. The module's `info(actor)` and
`alive(actor)` are the same functions. A handle stays its actor's: once the actor is gone, it never reaches the actor
that takes its place. Handles are not compared with `===` (two snapshots of one actor hold two handle objects): use
`key` for that.

## Events

| Event | When |
|---|---|
| `removed` | an actor is gone: the game deleted it, or stopped updating it for three frames that updated others |
| `spawned` | an actor appeared: the first frame the game updated it |
| `died` | an actor's life went from above 0 to 0 (once, until it comes back above 0) |
| `lifted`, `thrown`, `dropped` | something liftable was picked up, thrown, or left the hand ([below](#lifting-and-throwing)) |
| `damaged` | an actor was hit: once a hit, with `amount` (after the mods' [rules](rules.md)), the `life` it left and `sourceKind` (`player`, `other` or null) |

The first three carry `{ actor, key, type, file, frame }` (every event has the actor's `type` and `file`), and every
event takes a filter instead of options: `spawned.on(fn, { type: "Enemy_BigOcto" })` calls `fn` for that type only,
`spawned.on(fn, { file: "Obj_Pot_A_01" })` for that actor file, `died.on(fn, { key })` for one actor (every field given
must hold). They fire in the table's order, after the items' events, once the frame's list is whole: a listener
calling `list()` sees it all. When a mod starts listening, the actors already there are not told again; `list()` has
them. Another actor in a gone one's place (a respawned enemy, or one whose type or file could not be read at first) is a new
actor: `removed` for the old one, `spawned` for it, with a new key.

**How the game shows its actors** ([docs/dev/reference/actors.md](../dev/reference/actors.md)): Longshot sees each actor the game updates in a
frame. An actor the game stops updating for a while (perhaps one frozen far from Link) is removed, and spawns again with
a new key when it moves again. Whether the game freezes far actors, and how far, is still to be seen in a run. A bomb
put back in the bag is not deleted: the game hides it and keeps it to use again. While it is still updated it stays the
same actor (`visible` false, `lift` `putAway`); once it is not, it is removed, and the next bomb out of it may be a new
actor at the same place in memory, which gets a new key.

## Lifting and throwing

Pots, rocks, bombs and the like have a **liftable** component, and `lift` is its state:

| `lift` | |
|---|---|
| `free` | on its own (also while the component is not active) |
| `lifting`, `carried` | being lifted, held up |
| `puttingDown`, `putDown` | being put down, just put down |
| `thrown` | thrown, in the air |
| `fell` | dropped by the game from the hand: a bomb that went off while held, a hit |
| `puttingAway`, `putAway` | being put away, put away (a bomb back in the bag) |

The events are that state's changes, seen once a frame at the serial point:

| Event | When | Also carries |
|---|---|---|
| `lifted` | it is bound to its lifter (`lifting`, `carried`, or being put down or away) and was not | `lift`, `position` |
| `thrown` | it is `thrown` and was not | `velocity`: the one the game threw it with, in metres a second (null when unread) |
| `dropped` | it was bound and is neither bound nor `thrown` now | `how`: `"put"` (put down or away) or `"fell"` (dropped by the game) |

A change that comes and goes within one frame is not seen. **Who** lifted it is not read yet (the liftable keeps a link
to its lifter that Longshot does not follow); in practice it is Link. **Bombs**: `light(bomb)` (`actors.write`) lights its fuse
the way fire would: for a few frames the bomb's own behaviour is told it is lit, and it lights itself; the countdown and
the blast are the game's. It answers false for an actor that cannot be lit this way. How long a fuse has left is not
read ([docs/dev/reference/actors.md](../dev/reference/actors.md#bombs)).

```js
import { light, list } from "longshot/actors";
for (const b of list({ type: "Weapon_Bomb", nearest: true, limit: 1 })) light(b.actor);   // (the nearest bomb)
```

## Writes

With the permission `actors.write` ("Can change the characters, enemies and things around you: their health, where they
are, which way they face, how they move, whether they are seen, what they hold on to and what their behaviour is told",
a high-risk one the player is asked about in words),
a mod changes an actor, always **through the game's own setter** for that thing, never by writing its memory:

```ts
import { died, list, setLife } from "longshot/actors";

died.on((e) => {                                         // a defeated enemy's kin heal to full
  for (const a of list({ type: e.type }))
    if (a.life !== null && a.maxLife !== null && a.life < a.maxLife) a.actor.setLife(a.maxLife);
});
```

| Method | What it does (the game's way) | Refused (ArgumentError) | False when (besides not in play, or the actor gone) |
|---|---|---|---|
| `actor.setLife(life)` | sets its health, 1 to its `maxLife`, with a compare-and-swap as the game's own writes of it | 0, more than `maxLife`, a fraction (never clamped) | no health, defeated (life 0), or Link (his is `player.set`'s) |
| `actor.setPosition(position)` | moves it: a character's controller is put at the point (`OneShotPhysicsCctChangePosition`'s method); a physics object's rigid body gets its transform (`OneShotPhysicsRigidBodyChangePositionAndRotation`'s setter) with the rotation it has | not finite, or beyond 1,000 km | neither a character controller nor a rigid body |
| `actor.setRotation({ yaw, pitch, roll })` | turns it: a character's controller takes the rotation (`OneShotCctChangeRotation`'s method), a physics object's rigid body its transform with the position it has. Its own behaviour may turn it again (an enemy facing Link): one turn, not a lock | not finite, beyond 3,600 degrees, a field left out | neither |
| `actor.setVelocity({ x, y, z })` | metres a second: a character's controller takes it as its velocity (what `ExecutePhysicsCctSetLinearVelocityMps` calls, every frame it runs: a character's own behaviour sets its own again, so a write moves it for a moment); a physics object's rigid body as its linear velocity (`OneShotPhysicsRigidBodySetVelocityMps`'s setter: the game then flies it) | not finite, beyond 100 m/s on an axis | neither |
| `actor.setVisible(visible)` | shows or hides its model, as `OneShotSetModelVisible` does; a hidden actor still hits and can be hit, and the game's own events may show it again | not a bool | no model |

All are also the module's functions (`setLife(actor, life)` and so on), and all answer at the call whether the write is
taken. **A write is never made at the call**: the game updates each actor on its own threads, so the write waits for the
actor's next update and is made there, on the game's thread for that actor, before that update's hits (a hit in the same
frame lowers the new health). `info()` and `list()` show it from the frame after. A later write to the same field of an
actor in a frame wins (writes of other fields are made together); a write its actor does not take within three frames
(frozen out of range, or gone) is dropped. A mod writes to at most 64 actors a frame (LimitError). The
[pack-heal](../../modapi/examples/pack-heal) example heals an enemy's kin when one is defeated; the
[spin-lift](../../modapi/examples/spin-lift) one turns Octoroks and makes throws fly higher.

**Link** is an actor too (`list({ type: "Player" })`): `setPosition`, `setRotation` and `setVelocity` work on him as on
any character, under `actors.write`; `player.set` stays the writes of his flags (life, rupees, under `state.write`).
His own controls set his facing and velocity every frame, so a write to them lasts a moment at most.

**Scale** is read only: the game's own scale change tells each of the actor's components of it, one by one, and doing
that from outside the game's events was not shown safe.

## Spawning

`spawn({ type, position, rotation? })` makes an actor appear, under the permission `actors.spawn` ("Can make
characters, enemies and things appear in your game, and take away the ones it made", high risk; apart from
`actors.write`: a mod that only heals or moves actors cannot add them). It asks the game's own create for the actor's
type (the game's name of its actor file, `Enemy_Octorok`, `Obj_Pot_A_01`; or the mod's own actor, `:id`) at the
place, as the game's events ask for one. That name and `list()`'s `type` are different names where an actor's kind is
not its file: a pot is spawned as `Obj_Pot_A_01` and listed as `Pot` (an enemy's are often the same, `Enemy_Octorok`);
the name it was spawned by is its `file`, so `list({ file: "Obj_Pot_A_01" })` finds the pots of that kind. The game loads the actor over the next frames; once it is made it is taken into the map at that place,
and the Promise settles with its **key** (`ActorInfo.key`: `list({ key })` gives the actor, and `spawned` tells it to a
mod that holds `actors.read`):

```ts
import { remove, spawn } from "longshot/actors";
import { after } from "longshot/game";
import { state } from "longshot/player";

const at = state()?.position;
if (at) {
  const key = await spawn({ type: "Enemy_Octorok", position: { x: at.x, y: at.y, z: at.z + 6 }, rotation: { yaw: 180 } });
  if (key !== null)
    after(60, () => remove(key));   // (gone a minute later, if it is still there)
}
```

It settles with **null** when the game makes nothing: no actor of that type, the game gave the request up, nothing made
in 20 seconds, play stopped first (a map change, a load, the title screen), or the call came outside play. It is null
too for an actor the game made but never updated where the list sees it (removed again after 120 frames). Spawning
happens in play only: while a menu, a pause or an event holds the game, the request waits (at most those 20 seconds).

`spawn` throws ArgumentError at the call for a `type` that is not 1 to 63 letters, digits and `_` (or a `:id` the mod's
content lacks), a position not finite or beyond 1,000 km on an axis, or an angle not finite or beyond 3,600 degrees.

What a mod spawned is **its own**. `remove(key)` takes it away again (the game's own delete, at Link's next update in
play; `removed` tells when it is gone) and answers false for an actor of the game's or of another mod, and for one gone
already. Everything a mod spawned goes when it **stops or reloads**; the game takes spawned actors with their **map**, as it
takes its own, and by its own rules (an enemy defeated is gone, and its key with it).

Limits: a mod has at most **16** actors spawned or waiting at once and calls `spawn` at most **8** times in 60 frames
(LimitError past either); all mods together, 64. A mod with `actors.spawn` changes the world every player shares, so its
manifest must say `"multiplayer": "all"` or `"host"` ([the manifest](manifest.md)): `"local"`, the default, is
refused. In a **co-op room** `spawn` is NotAvailableError (its `feature` is
`actors.spawn`): there an actor one player makes has to exist in every member's game, and spawning becomes a
shared-world event when co-op lands ([#68](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68)).

The [octorok-ambush](../../modapi/examples/octorok-ambush) example spawns an Octorok a few seconds after Link enters a map
and removes it a minute later. Spawning itself has run in the game (the feature tests spawn a pot and an Octorok), but this example has not; what a
run of it must show is in
[docs/dev/reference/actors.md](../dev/reference/actors.md#what-a-game-run-has-to-confirm).

## Attaching

`attach(child, parent, { bone, offset?, rotation?, mode? })` (the permission `actors.write`) fixes one actor to a bone of
another's model, as the game holds an item in a hand: it is the game's own **model bind**, the one its behaviour trees
make with their action `OneShotModelBindSetModelBind`. From the child's next update on, the game places the child at
the parent's bone each frame, moved by `offset` (metres, in the bone's own space) and turned by `rotation` (degrees),
as `mode` says:

| `mode` | The child follows | The game's name |
|---|---|---|
| `rotTrans` (left out) | the bone's position and rotation | `RotTrans` |
| `rotYOnlyTrans` | the bone's position, and only its turn about the up axis | `RotYOnlyTrans` |
| `scaleRotTrans` | the bone's position, rotation and scale | `ScaleRotTrans` |
| `trans` | the bone's position only: it keeps its own turn (how the game binds a carried pot) | `Trans` |
| `transModelRot` | the bone's position, and the parent model's rotation | `TransModelRot` |
| `scaleTrans` | the bone's position and scale | `ScaleTrans` |

```ts
import { attach, attached, detach, list } from "longshot/actors";

const [link] = list({ type: "Player", limit: 1 });
const [pot] = list({ file: "Obj_Pot_A_01", limit: 1 });   // (its file, what spawn takes; its type is "Pot", every pot's)
if (link && pot && attach(pot.actor, link.actor, { bone: "Head", offset: { x: 0, y: 0.5, z: 0 } })) {
  // ... later
  if (attached(pot.actor))
    detach(pot.actor);
}
```

- **The bone** is a name of the parent's model, as the game's data names its bones (1 to 63 printable ASCII
  characters, no space). A name the model lacks leaves the child where it was: nothing tells the mod. `offset` is
  within 1,000 m on each axis and `rotation`'s angles within 3,600 degrees (ArgumentError past either).
- **The child** must be an actor the mod may write: **never Link** (ArgumentError: his place is the game's and
  `player.setPosition`'s), never the parent itself (ArgumentError). The **parent** can be any actor, Link too.
- **Arbitration**: an actor the game holds already (one being carried, equipped, or bound by its own behaviour) is not
  attached: the call returns false. One another mod attached is ArgumentError, naming that mod. Attaching an actor this
  mod attached already moves it: the old bind is cleared and the new one made at the same update.
- **It ends** with `detach(child)` (true when it was this mod's; the game's clear, at the child's next update), when
  either actor **dies** or **goes** (a map change takes both), when the **game binds the child** itself (its bind stands;
  `attached()` turns false), and when the mod **stops or reloads**. `attached(child)` is true while this mod's
  attachment stands (it needs only `actors.read`).
- **A breakable child bound into its parent's body may break.** The game places the child at the bone and nothing
  more: its own collision and its own behaviour go on. The first game run that made a bind (2026-11-20) bound a pot to
  Link's hand bone, `Weapon_R`: the game made the bind, and in the same frame the pot died (damage not Link's), dropped
  a green rupee and was removed by the game. Give a breakable child an `offset` that keeps it clear of the parent's
  body, or attach one that does not break (an equipment actor such as `Weapon_DekuStick`, which the game binds in
  Link's hand itself). The attachment ends then: `attached()` turns false, the `died` event fires for the child, and
  the host's log says `an attachment ended (the child died: ...)`. When the game carries a pot it does more than bind
  it (its lifting sets the pot's own state too); that is not done here
  ([the reference](../dev/reference/actors.md#attaching) says what is known of it).
- **When**: in play only. Outside play, or for an actor that is gone or has no model bind, nothing is done and
  `attach` returns false.
- **Limits**: a mod has at most **16** actors attached at once, all mods together **64** (LimitError past either). In a
  **co-op room** `attach` is NotAvailableError (its `feature` is `actors.attach`), as spawning is.
- **Not offered**: the game's multi-bone bind, and a **physics joint** between two bodies (how the game carries a pot
  with weight): [docs/dev/reference/actors.md](../dev/reference/actors.md#attaching) says what is missing.

The [pot-hat](../../modapi/examples/pot-hat) example puts the nearest pot half a metre from Link's head bone. One game run
has made a bind (the pot in his hand, above, which broke); which bones follow as expected, and a child that lasts, are
still to confirm: what a run must show is in
[docs/dev/reference/actors.md](../dev/reference/actors.md#what-a-game-run-has-to-confirm).

## Answers

An actor's behaviour (its behaviour trees) asks the game questions: is it dead, is it thrown. `answer(query, filter, fn)`
(the permission `actors.write`) answers one of those questions **in place of the game**, for the actors the filter names.
An answer changes one thing only: the query's output, in the trees of that actor that ask it. What a tree does next is
its own, and may be nothing you can see: an Octorok answered `isDead` true fights on (a game run, 2026-11-20), as its
tree asks the question but does not die of the answer. **Answering `isDead` does not kill an actor.**

```ts
import { answer } from "longshot/actors";
import { state } from "longshot/player";

const hook = answer("isDead", { type: "Enemy_Keese" }, (keese) => {
  const me = state()?.position, at = keese.position;
  return me && at && Math.hypot(at.x - me.x, at.z - me.z) < 2 ? true : null;   // (null: the game's own answer)
});
// hook.off() stops it: the game's own answers from the next frame
```

| `query` | The game's question | Asked by the trees of |
|---|---|---|
| `isDead` | `QueryDeathIsDead`: is it dead | actors with a death component (enemies, most characters) |
| `isThrown` | `QueryLiftableIsThrownState`: is it in the air, thrown | actors Link can lift |
| `isPutAway` | `QueryLiftableIsPutState`: is it being put away, or put away | actors Link can lift (a bomb back in the bag) |

- **The filter** names a `type` (or `:id` for one of the mod's own), a `typePrefix`, a `file` (an actor file's name, or
  `:id`) or a `key`, at least one (ArgumentError with none): a hook is only ever asked about the actors it names.
- **`fn(actor)`** is called once a frame, at the frame's serial point after the `update` listeners, for each actor in
  the list that the filter matches (the first **32**), with its snapshot (an `ActorInfo`). It returns `true` or `false`,
  or `null` or `undefined` to leave the game's own answer. Its answer stands for that actor's trees **from the next
  frame** until the next call. It is synchronous and must return at once: each call has **1 ms**. A call that throws,
  runs over, or returns anything else gives no answer that frame (the game's stands) and counts as a fault of the mod's.
- **Arbitration**: where two mods answer for the same actor, the first in load order wins; within a mod, its first hook.
- **Limits**: a mod has at most **8** hooks at once, all mods together **64** (LimitError past either).
- **Cost**: with no hook, nothing is read or called, and the game's question costs one load more than it did.
- **Seeing it work**: while a hook answers, the mod's own log says, at most every 120 frames, how often the game's trees
  asked the query of an answered actor and took an answer that was not the game's (`answers: isDead: the game's trees
  asked it 1199 times of an answered actor and took an answer not the game's 1199 times ...`). Asked 0 times: no tree
  of those actors asks that query; taken 0 times: every answer was the game's own already. The fake game does not run trees: its `game.answers(query)` is what
  the game is given.
- **The risk**: an answer can change what an actor's tree decides, as a write changes what the actor is, so it is
  `actors.write`'s, as the writes are.

The [keese-ko](../../modapi/examples/keese-ko) example answers `isDead` true for the Keese near Link; what a Keese's
tree does with it has not been seen in a game run yet ([docs/dev/reference/actors.md](../dev/reference/actors.md#what-a-game-run-has-to-confirm)).

## Behaviour of your own: scripted components

A mod's behaviour for a kind of actor (flee when hurt, glow when lifted) is a **scripted component**: callbacks for an
actor's spawn, its frames (at a rate the component chooses), its hits, its death and its lift, each actor with a state
of its own, run from this page's snapshot and events and writing through this page's writes. It is attached to the
mod's new actors by `content.actor`'s `scripts`, or to any of the game's types with `attach`:

```ts
import { attach, component } from "longshot/behaviour";
import log from "longshot/log";

const glow = component("mymod.Glow", {
  state: () => ({ hits: 0 }),
  onDamaged(a, s) { s.hits++; },
  onDied(a, s) { log.info(`${a.type} took ${s.hits} hits`); },
});
attach("Enemy_Octorok", glow);
```

[Behaviour](behaviour.md) is the guide: the callbacks, the rates, the caps, and behaviour trees.

## Testing

The fake game's actors are the ones a test places: `game.setActor(key, { type, file, life, maxLife, position, movable,
body, rotation, scale, velocity, onGround, visible, lift, thrownVelocity })` (the key is the test's own name for it; an
actor with `file` and no `type` has its file's name as its type, as the game's without a life component; `movable:
false` is an actor without a character controller, and with `body: true` a physics object with a rigid body: the
writes answer false for one with neither; `visible: null` is one without a model; a change of `lift` fires `lifted`,
`thrown` or `dropped` at the next poll, `thrown` carrying `thrownVelocity`), `game.removeActor(key)`, and `game.damage({ target: key, hit })` to hit one. As in the game, a placed
actor is spawned at the next frame's serial point, after `update`, so a HUD reading `list()` at `update` shows it a
frame later. A write a mod makes is applied after the frame's update listeners, as the game makes it at the actor's next
update: the next frame's `list()` shows it, and `game.actorWrites` lists those made (`{ key, life?, position?, rotation?,
velocity?, visible? }`).

A spawn is made at the next frame's poll (in play: `enterMap` first) and its Promise settles with the list's key then;
`game.spawned` holds `{ live, ended }`: each live spawn's `testKey` (the actor's key for `setActor` and `removeActor`: the
game defeating it), `key`, `type`, `position`, `rotation` and `state` (`asked`, `made`, `removing`), and each ended one's
`why` (`removed`, `refused`, `gone`, `closed` for a map change, `stopped`). `game.refuseSpawn(type)` makes the game make
none of a type (the Promise settles with null), and `game.setCoopRoom(true)` puts the game in a co-op room.

An attachment is made at the frame after the call; `game.attached` holds `{ live, ended }`, by the test's actor keys:
each live one's `child`, `parent`, `bone`, `mode`, `offset`, `rotation` and `state` (`asked`, `made`), and each ended
one's `why` (`detached`, `gone`, `died`, `parent` for a parent that died or went, `busy`, `stopped`).
`game.holdActor(key)` makes the game hold an actor itself (`attach` returns false for it). `game.answers(query)` is what
the game's question answers from the next frame for the actors a hook answered for, by the test's keys
(`{ near: true }`); an actor left out keeps the game's own answer. The fake game does not time a hook's call (it stops
only one that never returns, after 2 s, as any callback); in the game each call has 1 ms.

## Not yet

- **Spawning and attaching in a co-op room**: NotAvailableError until co-op lands, where each becomes a shared-world
  event ([#68](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68)).
- **A physics joint** between two actors' bodies, and the game's multi-bone bind: [Attaching](#attaching).
- **Other questions** of the trees (an actor's life, whether it is carried): [docs/dev/reference/actors.md](../dev/reference/actors.md#answers)
  says which were read and why they are not offered.
- **Removing an actor the mod did not spawn**: not offered.
- **Bombs**: the fuse's time left: [Lifting and throwing](#lifting-and-throwing).
- **Who lifted something**, an actor's behaviour tree's state, target and alertness: [What an actor reads](#what-an-actor-reads).
- **Who dealt a hit** (`damaged`'s attacker): only its kind is read (`sourceKind`).
