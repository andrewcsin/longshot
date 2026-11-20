# Keese KO

A Keese that comes within 2 m of Link is told by its own behaviour that it is dead, and its tree does what it does
with that.

What it shows:

- **answering a behaviour query** ([Actors](../../../docs/modding/actors.md#answers)): `answer("isDead", { type },
  fn)` answers the game's own question `QueryDeathIsDead` for the actors the filter names, under `actors.write`.
  `fn` is called once a frame for each Keese in the list, with its snapshot, and returns `true` or `null` (the game's
  own answer); it must return at once (1 ms a call);
- the filter: a hook is only ever asked about the actors it names, so a mod pays nothing for the rest;
- `removed` with a filter, telling the mod when a Keese is gone.

What a Keese's tree does when it is told it is dead is the game's own (its death is what the notes expect), and no
game run has confirmed it yet: [docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md#what-a-game-run-has-to-confirm).

Its tests ([test/ko.test.ts](test/ko.test.ts)) read the query's answers from the fake game's `answers("isDead")`. Run
them from the root of a Longshot checkout:

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/keese-ko
```

Nothing is built: the game compiles `src/` as it loads the mod (`"entry": "src/main.ts"`), as the fake game does.
