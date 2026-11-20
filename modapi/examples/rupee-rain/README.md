# Rupee Rain

A debug mod that changes the game: while its switch is on, Link gets 5 rupees every half second, up to what his
wallet holds (999 until the game's wallet is read), and then the mod turns its own switch off. The first example with
the permission `state.write` ([Writes](../../../docs/modding/writes.md)).

What it shows:

- a manifest asking for `state.read` and `state.write`, and requiring the features it writes through
  (`game.flags.set`, `player.set`);
- `player.set({ rupees })` inside its range: the mod clamps before it writes, because a value outside is refused
  (`ArgumentError`), not clamped;
- `flags.set` on a switch (0 or 1);
- waiting outside play: writes are taken only while `state().mode` is `play` (anywhere else they write nothing and
  return `false`), so the rain pauses in the pause menu, loads and cutscenes;
- when a write lands: after this frame's `update`, so the frame that wrote reads the old count and the next one the
  new;
- `frame` for time (`dt`) and `update` for reading and writing.

The switch's name, `example.rupee-rain`, is made up for the example: a real debug mod takes one from Longshot's flag
name list, or turns itself on another way.

Its tests ([test/rain.test.ts](test/rain.test.ts)) check that nothing happens while the switch is off, the rain's
pace, that it stops when switched off, that it fills to 999 and never past it and then turns its switch off, that it
waits outside play, that a write lands after update, and what it meets without `player.set` or without `state.write`. They read
`game.writes`, the fake game's record of every write.

Run them from the root of a Longshot checkout (Node 22.13 or later, which compiles TypeScript itself; or `npm test` here
after `npm install`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/rupee-rain
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

or, in this folder after `npm install`, `npm test`.

**Saves:** what it writes is the game's own rupee count, which the next save keeps. Play it on a save you do not mind.
