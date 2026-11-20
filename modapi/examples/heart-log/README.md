# Heart Log

The smallest useful script mod, and the one [the author's guide](../../../docs/modding/scripting.md) walks through:
it writes Link's hearts to the log whenever they change.

What it shows:

- a manifest with one permission (`state.read`) and the two features it cannot do without (`player.state.life`,
  `player.state.maxLife`), so the fields it reads are never null (its `longshot-env.d.ts`, which the build writes from
  `requires`, tells TypeScript so);
- imports of the API's modules, by name (`update` from `longshot/game`) and whole (`player`, `log`); the module's
  top level runs once and subscribes, then the mod lives in an `update` listener;
- `player.state()` is `null` when there is no Link (the title screen, loading), and quarter hearts turned into hearts;
- the TypeScript layout: `src/` built to `dist/`, and `mod.json`'s `entry` naming the built file, `dist/main.js`.

Its tests ([test/hearts.test.ts](test/hearts.test.ts)) check that it loads quietly, silence on the title screen, one
line per change, starting again after the title screen, and that the mod cannot subscribe without `state.read`.

It is written in TypeScript: [src/main.ts](src/main.ts), tests in `test/*.test.ts`, the
[recommended tsconfig.json](../../../docs/modding/scripting.md#typescript-settings), and `typescript` in
`package.json`'s devDependencies. Its `dist/main.js` is committed, built from the source (its first line says so), as
every example's is: Longshot's own checks run it in the game's real runtime (tests/test_modrt.py), where no compiler is. After changing `src/`, run `npm run build` and
commit `dist/` with it; `longshot-mod build --check` says whether they still match.

In this folder, after `npm install`:

```sh
npm test            # longshot-mod test: the tests in the fake game, compiling src/ and test/ on the fly
npm run check       # longshot-mod check: mod.json, and the types with tsc --noEmit
npm run build       # longshot-mod build: src/ to dist/, the JavaScript the game loads
npm run pack        # longshot-mod pack: build, then local.heart-log_0.1.0.lsmod
```

Or from the root of a Longshot checkout with no install, on Node 22.13 or later (which compiles TypeScript itself):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/heart-log
```
