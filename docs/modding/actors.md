# Actors

The game's live actors (the spec's 9.3): Link, enemies, characters, objects with behaviour. `longshot/actors` gives a
frozen list of them each frame, a handle per actor, and events when one appears, goes or dies. It needs the permission
`actors.read` ("Can see the characters and enemies around you").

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

The [enemy-hud](../../modapi/examples/enemy-hud) example lists the enemies around Link with their health on the HUD.

## What an actor is here

| `ActorInfo` field | |
|---|---|
| `actor` | the actor's handle (below) |
| `key` | a text naming this actor, the same in each of its snapshots and events and never another's: to keep things by actor |
| `type` | the game's own name for it: `Player` for Link, `Enemy_Octorok`, `Npc_Mido`; empty when it could not be read |
| `position` | where it is, in metres, or null |
| `life`, `maxLife` | its health and most health in quarter hearts, or null for an actor without health |
| `frame` | the game frame of the snapshot |

`list(filter?)` gives every live actor in the order they appeared, at most 1,024. The list is made once a frame, at the
frame's serial point after `update`: what it says is the actors as the game left them at the end of its last frame. A
snapshot never changes; ask again in a later frame.

A map holds hundreds of actors, and each one in the list is an object the script makes and frees. Say which you want,
and the host chooses them before any object is made:

| Field | Keeps |
|---|---|
| `type` | the actors of exactly this type (`"Enemy_Octorok"`) |
| `typePrefix` | the actors whose type starts with it (`"Enemy_"`: every enemy) |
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

Each payload is `{ actor, key, type, frame }`, and each event takes a filter instead of options:
`spawned.on(fn, { type: "Enemy_BigOcto" })` calls `fn` for that type only, `died.on(fn, { key })` for one actor (every
field given must hold). They fire in that order, after the items' events, once the frame's list is whole: a listener
calling `list()` sees it all. When a mod starts listening, the actors already there are not told again; `list()` has
them. Another actor in a gone one's place (a respawned enemy, or one whose type could not be read at first) is a new
actor: `removed` for the old one, `spawned` for it, with a new key.

**How the game shows its actors** ([docs/dev/reference/actors.md](../dev/reference/actors.md)): Longshot sees each actor the game updates in a
frame. An actor the game stops updating for a while (perhaps one frozen far from Link) is removed, and spawns again with
a new key when it moves again. Whether the game freezes far actors, and how far, is still to be seen in a run.

## Writes

With the permission `actors.write` ("Can change the characters and enemies around you: their health, and where they
stand", a high-risk one the player is asked about in words), a mod sets an actor's health or moves it:

```ts
import { died, list, setLife } from "longshot/actors";

died.on((e) => {                                         // a defeated enemy's kin heal to full
  for (const a of list({ type: e.type }))
    if (a.life !== null && a.maxLife !== null && a.life < a.maxLife) a.actor.setLife(a.maxLife);
});
```

| Method | What it does | False when |
|---|---|---|
| `actor.setLife(life)` | sets its health, 1 to its `maxLife` (0, more, or a fraction: ArgumentError, never clamped) | not in play; the actor is gone, has no health, was defeated (its life is 0), or is Link (his is `player.set`'s) |
| `actor.setPosition(position)` | moves it, as the game's own events move a character (its character controller is put at the point; where it stands then is the game's) | not in play; the actor is gone, or the game moves it another way (no character controller: many enemies and objects) |

Both are also the module's functions (`setLife(actor, life)`, `setPosition(actor, position)`), and both answer at the
call whether the write is taken. **A write is never made at the call**: the game updates each actor on its own threads,
so the write waits for the actor's next update and is made there, on the game's thread for that actor, before that
update's hits (a hit in the same frame lowers the new health). `info()` and `list()` show it from the frame after. A
later write to the same actor in a frame wins; a write its actor does not take within three frames (frozen out of range,
or gone) is dropped. A mod writes to at most 64 actors a frame (LimitError). The [pack-heal](../../modapi/examples/pack-heal)
example heals an enemy's kin when one is defeated.

**Spawning** (`actors.spawn`) is not offered: the game's own way of creating an actor from code was found, but it is
asynchronous, keeps records the caller must own and release across frames, and its safety from Longshot's frame point is
not shown ([docs/dev/reference/actors.md](../dev/reference/actors.md#spawning)).

## Testing

The fake game's actors are the ones a test places: `game.setActor(key, { type, life, maxLife, position, movable })` (the
key is the test's own name for it; `movable: false` is an actor without a character controller, which `setPosition`
answers false for), `game.removeActor(key)`, and `game.damage({ target: key, hit })` to hit one. As in the game, a placed
actor is spawned at the next frame's serial point, after `update`, so a HUD reading `list()` at `update` shows it a
frame later. A write a mod makes is applied after the frame's update listeners, as the game makes it at the actor's next
update: the next frame's `list()` shows it, and `game.actorWrites` lists those made (`{ key, life?, position? }`).

## Not yet

- **Spawning and removing actors** (the spec's 18): [above](#writes).
- **Labels in the world** over an actor: `<World at={actor}>` ([Mods' UI](ui.md#world-labels-over-the-world)) follows it
  each frame, drawn over the picture; depth-tested ones (hidden behind a wall) come with the world layer (the spec's 10.2).
- **`damaged`** (each hit as an event): hits happen on the game's threads; a mod changes them with
  [rules](rules.md), and sees their result in `life`.
