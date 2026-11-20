# First Mod

The mod that [your first mod](../../../docs/modding/getting-started.md) builds, step by step: it writes Link's hearts to
the log when they change, and shows them on the HUD, in red at the number of hearts the player chooses in the mod's
settings ("Warn at", 1 heart at first).

What it shows:

- a manifest with two permissions (`state.read`, `ui.hud`), the two features it requires, and one declared setting (a
  slider);
- an `update` listener that reads `player.state()` (null when there is no Link) and logs with `longshot/log`;
- a HUD in TSX: `mount()` of a `Hud`, `useGame` (it renders again only when the hearts change) and `useSetting` (the
  player's choice, read and heard);
- the TypeScript layout: [src/main.tsx](src/main.tsx), built to `dist/main.js` (the file the game runs) by
  `longshot-mod build`, which compiles `.tsx` with the mod's own `tsc`, TypeScript 7 ([tsconfig.json](tsconfig.json):
  `"jsx": "react-jsx"`, `"jsxImportSource": "longshot/ui"`; [package.json](package.json) pins `"typescript": "7.0.2"`). `dist/` is committed, as heart-log's is, and
  `tests/test_modapi_schema.py` checks that it is what the build makes (`longshot-mod build --check`): run
  `npm run build` after changing the source.

Its tests ([test/first-mod.test.ts](test/first-mod.test.ts)) check the log lines, read the HUD from the fake game's tree,
change the setting as the player would (`game.setSetting`), and check that the mod does not start without `state.read`.

Its Node is in [mise.toml](mise.toml) (Node 24, an LTS line; `longshot-mod` needs 22 or later): with
[mise](https://mise.jdx.dev) installed, mise puts it on the PATH in this folder (`mise install` the first time). A Node
22 or later of your own works too.

In this folder, after `npm install` (which brings TypeScript 7.0.2 and its `tsc`), `npm test`; or from the root of a
Longshot checkout, with a TypeScript 7 `tsc` (this folder's after `npm install`, or one named by `LONGSHOT_TSC`, or on
the PATH; Node's own type stripping does not compile TSX):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/first-mod
```
