# Save Tally

Remembers, for each save, the frame at which each of a few goals (made-up flag names) was first done, and across every
save on this PC how many times each goal has been first done. It is the example of [storage](../../../docs/modding/storage.md):

- `storage.save` keeps `firstDone` with the save slot: committed when the game saves, back to the last save when the
  game loads it again, copied and deleted with the slot;
- `storage.global` keeps `times` for all play on this PC (it does not go back with a reload: a goal done, reloaded
  away and done again counts twice);
- `storage.profile` holds `announce` (`false` keeps the log quiet), for the mod list it was set in;
- a migration: version 0.1.0 kept `done`, a list of names (schema 1); 0.2.0 keeps `firstDone` (schema 2), and moves a
  0.1.0 save to it the first time it sees it. A save written by a newer version is refused (`NewerData`) and left as it is.

Its tests ([test/tally.test.js](test/tally.test.js)) drive the fake game's save moments: `saveGame`, `loadSlot`,
`reload`, `copySlot`, `deleteSlot`, `toTitle`, `seedStorage` (data as an earlier version left it) and a restart
(`new FakeGame({ storage: game.storageSnapshot() })`).

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/save-tally
```

The same mod runs in the real runtime with a stub host in `tests/test_modstore.py`.
