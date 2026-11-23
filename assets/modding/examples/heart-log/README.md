# Heart Log

The smallest useful script mod, and the one [the author's guide](../../docs/scripting.md) walks through:
it writes Link's hearts to the log whenever they change.

What it shows:

- a manifest with one permission (`state.read`) and the two features it cannot do without (`player.state.life`,
  `player.state.maxLife`), so the fields it reads are never null (its `longshot-env.d.ts`, which `longshot-mod check` writes from
  `requires`, tells TypeScript so);
- imports of the API's modules, by name (`update` from `longshot/game`) and whole (`player`, `log`); the module's
  top level runs once and subscribes, then the mod lives in an `update` listener;
- `player.state()` is `null` when there is no Link (the title screen, loading), and quarter hearts turned into hearts;
- the TypeScript layout: `mod.json`'s `entry` naming the source, `src/main.ts`, which the game compiles as it loads it.

Its tests ([test/hearts.test.ts](test/hearts.test.ts)) check that it loads quietly, silence on the title screen, one
line per change, starting again after the title screen, and that the mod cannot subscribe without `state.read`.

It is written in TypeScript: [src/main.ts](src/main.ts), tests in `test/*.test.ts`, the
[recommended tsconfig.json](../../docs/scripting.md#typescript-settings), and `typescript` in
`package.json`'s devDependencies, for `npm run check`. There is nothing to build: the game compiles `src/` as it loads
it, with the oxc the game links, and the fake game with oxc-transform, the same compiler, so the tests run what the game
runs.

In this folder, after `npm install`:

```sh
npm test            # longshot-mod test: the tests in the fake game, compiling src/ and test/ on the fly
npm run check       # longshot-mod check: mod.json, and the types with tsc --noEmit
npm run pack        # longshot-mod pack: mod.json, src/ and assets into local.heart-log_0.1.0.lsmod
```

Or from the root of a Longshot checkout, on Node 22 or later (after `npm install` in assets/modding/packages/mod-tools, which brings oxc-transform):

```sh
node assets/modding/packages/mod-tools/bin/longshot-mod.js test assets/modding/examples/heart-log
```
