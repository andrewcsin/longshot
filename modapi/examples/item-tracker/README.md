# Item Tracker

Logs each place Link checks (`check 3: <map>/<placement id>`) and each item that reaches his inventory (`item 5: 10 x
Item_Arrow_Normal (pickUp)`), and at the first frame in play how many he holds of a few items. Places the game resets
by itself (pots, grass, enemies) are counted but not logged.

What it shows:

- `checked.on()` and `granted.on()` of `longshot/items`, two events for two things: a chest opened, and the item it gave
  (spec 8.2; in a multiworld one comes without the other);
- the game's own names: items by their actor names (`Item_Bomb`), places by map and placement id, reasons as the game
  gives them (`pickUp`, `buy`, `event`...). [docs/dev/reference/items.md](../../../docs/dev/reference/items.md) says where each comes from;
- `held()` asked once, not every frame, since it calls into the game;
- `has()` per event, so a build that has items but not checks still logs items.

Its tests ([test/items.test.ts](test/items.test.ts)) script the fake game's `checkPlace`, `takeItem` and `setHeld`. Run
them from the root of a Longshot checkout (Node 22.13 or later, which compiles TypeScript itself; or `npm test` here
after `npm install`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/item-tracker
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.
