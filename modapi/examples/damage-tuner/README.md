# Damage Tuner

How much damage Link takes and deals, set with three declared settings: a scale for the hits he takes (half by default),
one for the hits he deals (double), and a cap that holds any hit of more than two hearts to two.

What it shows:

- **data rules** of `longshot/rules` ([Rules](../../../docs/modding/rules.md)): `damageTaken.add(...)` and
  `damageDealt.add(...)` take a value (a scale, a cap, a `where`), never a function. The game applies them itself, on
  its own threads, at each hit, and no code of the mod runs then;
- `where`: `sourceKind: "player"` keeps a rule to the hits Link deals, `damage: { min: 9 }` to the big ones;
- a `Rule` handle and its `remove()`, to put new rules in place of old ones when a setting changes;
- rules reaching the game at the end of the frame they are set in, and going when the mod stops;
- declared settings (`mod.json`'s `settings`) read with `useSetting`, and their defaults on a build that has no mods'
  settings yet (`NotAvailableError`).

Its tests ([test/tuner.test.ts](test/tuner.test.ts)) deal hits with the fake game's `damage()` and read `rules`. Run
them from the root of a Longshot checkout (Node 22 or later, after `npm install` in this folder: TSX needs its
`typescript`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/damage-tuner
```

It is TSX, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.tsx](src/main.tsx), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

In the game, the rules apply where the game writes an actor's life; the source's kind (`sourceKind`) is read from the
game but not yet confirmed by a run ([docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md)).
