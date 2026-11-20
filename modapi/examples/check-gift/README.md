# Check Gift

Each place Link checks gives him a bomb, once for each place. It is a multiworld client's core in a few lines: a check
is reported (here, to the log; a client sends it to its server), and an item arrives with a key that makes it once only.

What it shows:

- `grant(item, { key })` of `longshot/items` (the count left out: one): the grant waits in the mod's queue, kept on the PC, and is given at the next frame
  where the game can take an item; a second grant with the same key does nothing and says `known`;
- `granted` with `mod` and `key`, which tell the mod its own grant arrived;
- a save loaded after a grant and before the game saved gives the grant again, since that save does not have it.
  [docs/dev/reference/items.md](../../../docs/dev/reference/items.md) says how the game tells each;
- `pending()`.

Its tests ([test/gift.test.ts](test/gift.test.ts)) use the fake game's `checkPlace`, `saveGame` and `loadSlot`. Run them
from the root of a Longshot checkout (Node 22.13 or later, which compiles TypeScript itself; or `npm test` here after
`npm install`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/check-gift
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.
