# Heart Log

The smallest useful script mod, and the one [the author's guide](../../../docs/modding/scripting.md) walks through:
it writes Link's hearts to the log whenever they change.

What it shows:

- a manifest with one permission (`state.read`) and the two features it cannot do without (`player.state.life`,
  `player.state.maxLife`), so the fields it reads are never null;
- imports of the API's modules, by name (`update` from `longshot/game`) and whole (`player`, `log`); the module's
  top level runs once and subscribes, then the mod lives in an `update` listener;
- `player.state()` is `null` when there is no Link (the title screen, loading), and quarter hearts turned into hearts.

Its tests ([test/hearts.test.js](test/hearts.test.js)) check that it loads quietly, silence on the title screen, one
line per change, starting again after the title screen, and that the mod cannot subscribe without `state.read`.

Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/heart-log
```

or, in this folder after `npm install`, `npm test`.
