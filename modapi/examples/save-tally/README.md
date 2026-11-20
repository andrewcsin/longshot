# Save Tally

Remembers, for each save, the frame at which each of a few goals (made-up flag names) was first done, and across every
save on this PC how many times each goal has been first done. It is the example of [storage](../../../docs/modding/storage.md):

- `save` (of `longshot/storage`) keeps `firstDone` with the save slot: committed when the game saves, back to the last
  save when the game loads it again, copied and deleted with the slot;
- `global` keeps `times` for all play on this PC (it does not go back with a reload: a goal done, reloaded away and
  done again counts twice);
- `profile` holds `announce` (`false` keeps the log quiet), for the mod list it was set in;
- a migration: version 0.1.0 kept `done`, a list of names (data version 1); 0.2.0 keeps `firstDone` (data version 2),
  and moves a 0.1.0 save to it when it starts and each time `save.loaded` fires (before that frame's `update`). A save
  written by a newer version is refused (`NewerDataError`) and left as it is.

All three are a `Store`: `get`, `has`, `set`, `remove`, `keys`, `usedBytes`, `dataVersion`, `setDataVersion`.

Its tests ([test/tally.test.ts](test/tally.test.ts)) drive the fake game's save moments: `saveGame`, `loadSlot`,
`reload`, `copySlot`, `deleteSlot`, `toTitle`, `seedStorage` (data as an earlier version left it) and a restart
(`new FakeGame({ storage: game.storageSnapshot() })`).

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/save-tally
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

The same mod runs in the real runtime with a stub host in `tests/test_modstore.py`.
