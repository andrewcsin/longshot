# Enemy HUD

The enemies around Link with their health, on the HUD (top right), and how many were defeated.

What it shows:

- `list()` of `longshot/actors`: this frame's live actors as frozen snapshots (type, position, life, maximum, key),
  read inside `useGame` with an equality of its own, so the HUD is drawn again only when an enemy or its health changes;
- `died`, an actor's life going to 0, counted once;
- a filtered event: `spawned.on(fn, { type: "Enemy_BigOcto" })` hears that type only;
- an actor's `key`, the same in each of its snapshots and events, as a list's key.

Its permissions: `actors.read` for the actors, and `state.read` for `useGame`, which hears the game's `update`.

Labels over each enemy in the world come with the world layer (the spec's 10.2); this is the HUD's version.

Its tests ([test/hud.test.js](test/hud.test.js)) place actors with the fake game's `setActor`, hit them with `damage`
and take them away with `removeActor`. Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/enemy-hud
```

In the game the list is what the game updated in its last frame: an enemy frozen out of range for three frames leaves
it and comes back with a new key ([docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md)).
