# Speedrun Timer

Keeps a split for each stretch of a run spent in one area, and logs it when the area changes; back on the title
screen it logs the run's total and the time spent in each area. Time counts only in play: not while loading, paused or
in a movie.

What it shows:

- both events of a frame, each for its job: `frame` (first, with the real seconds since the last frame; it needs no
  permission) to count time, `update` (where the game's state is consistent) to read `state()` and give that time to
  an area;
- `mode` and `map` from `state()` of `longshot/game`, and `null` maps on the title screen;
- `requires` in `mod.json` for the features the mod cannot work without, so a game build that lacks one keeps it off
  rather than letting `frame.on()` throw `NotAvailableError`.

Its tests ([test/splits.test.js](test/splits.test.js)) drive area changes, pauses, loading and movies with
`enterMap`, `setState` and `toTitle`, step frames with a chosen frame time, and check each split, the run's summary, a
second run starting from split 1, that 1/60 s frames add up, and the refusals without `state.read` or without the
`frame` event.

Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/speedrun-timer
```

or, in this folder after `npm install`, `npm test`.
