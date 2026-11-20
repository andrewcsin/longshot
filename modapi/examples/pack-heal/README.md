# Pack Heal

When an enemy is defeated, the others of its kind within 20 m heal to full: a defeated Octorok's nearby kin are back at
full health. No damage rule and no hit changed: the mod writes the survivors' health once, when it hears of the defeat.

What it shows:

- **writes to actors** of `longshot/actors` ([Actors](../../../docs/modding/actors.md#writes)): `actor.setLife(n)`,
  which needs `actors.write` (a high-risk permission the player is asked about in words) and answers at the call whether
  the write is taken;
- that a write is **not made at the call**: the game updates each actor on its own threads, so the write is made at the
  actor's next update, on the game's thread for it, and the next frame's `list()` shows it;
- `died` with `list({ type })`, an actor's snapshot (`info()`) after its death, and `key` to tell actors apart.

Its tests ([test/heal.test.js](test/heal.test.js)) place enemies with the fake game's `setActor`, defeat one with
`damage()`, and read `actorWrites`. Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/pack-heal
```

In the game, the write is made where GameActor's per-frame method begins, before that frame's hits; this has not been
run in the game yet ([docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md#writes-to-actors)).
