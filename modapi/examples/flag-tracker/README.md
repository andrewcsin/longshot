# Flag Tracker

Follows a short list of the game's flags and logs the progress ("2 / 3") each time one of them is done or undone. The
flag names are made up for the example (`example.first-goal` and so on): a real tracker takes them from Longshot's flag
name list.

What it shows:

- reading `flags` of `longshot/game` safely: `has` before `get`, since `get` throws `UnknownNameError` for a name the
  build's list does not have;
- reporting changes, not every frame, so the log stays far below its limit of 100 lines a second;
- `has()` of `longshot` for a fallback: on a build that cannot read flags it says so once and stays quiet, instead of
  putting `game.flags` in `requires` (which would keep it off).

Its tests ([test/flags.test.js](test/flags.test.js)) set flags with `game.setFlag` and check the first report, one
report per change (two in one frame, a counter above 0, a flag set back to 0), a name the build lacks, reading on the
title screen, the fallback with `removeFeature("game.flags")` and `removeFeature("game.flags.get")`, and the refusal
without `state.read`.

Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/flag-tracker
```

or, in this folder after `npm install`, `npm test`.
