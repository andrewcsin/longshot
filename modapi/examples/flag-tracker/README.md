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

Its tests ([test/flags.test.ts](test/flags.test.ts)) set flags with `game.setFlag` and check the first report, one
report per change (two in one frame, a counter above 0, a flag set back to 0), a name the build lacks, reading on the
title screen, the fallback with `removeFeature("game.flags")` and `removeFeature("game.flags.get")`, and the refusal
without `state.read`.

It is written in TypeScript: [src/main.ts](src/main.ts), tests in `test/*.test.ts`, the
[recommended tsconfig.json](../../../docs/modding/scripting.md#typescript-settings), and `typescript` in
`package.json`'s devDependencies. Its `dist/` is committed, built from `src/` (each file's first line says so): what
the game loads from this folder. After changing `src/`, run `npm run build` and commit `dist/` with it;
`longshot-mod build --check` says whether they still match.

In this folder, after `npm install`:

```sh
npm test            # longshot-mod test: the tests in the fake game, compiling src/ and test/ on the fly
npm run check       # longshot-mod check: mod.json, and the types with tsc --noEmit
npm run build       # longshot-mod build: src/ to dist/, the JavaScript the game loads
npm run pack        # longshot-mod pack: build, then local.flag-tracker_0.1.0.lsmod
```

Or from the root of a Longshot checkout with no install, on Node 22.13 or later (which compiles TypeScript itself):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/flag-tracker
```
