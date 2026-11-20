# Enemy HUD

The enemies around Link with their health, on the HUD (top right), and how many were defeated.

What it shows:

- `list({ typePrefix: "Enemy_" })` of `longshot/actors`: this frame's live enemies as frozen snapshots (type, position,
  life, maximum, key), chosen by the host before any object is made,
  read inside `useGame` with an equality of its own, so the HUD is drawn again only when an enemy or its health changes;
- `died`, an actor's life going to 0, counted once;
- a filtered event: `spawned.on(fn, { type: "Enemy_BigOcto" })` hears that type only;
- an actor's `key`, the same in each of its snapshots and events, as a list's key.

Its permissions: `actors.read` for the actors, and `state.read` for `useGame`, which hears the game's `update`.

Labels over each enemy in the world are [enemy-names](../enemy-names); this is the HUD's version.

Its tests ([test/hud.test.ts](test/hud.test.ts)) place actors with the fake game's `setActor`, hit them with `damage`
and take them away with `removeActor`. Run them from the root of a Longshot checkout (Node 22 or later, after `npm
install` in this folder: TSX needs its `typescript`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/enemy-hud
```

It is TSX, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.tsx](src/main.tsx), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

In the game the list is what the game updated in its last frame: an enemy frozen out of range for three frames leaves
it and comes back with a new key ([docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md)).
