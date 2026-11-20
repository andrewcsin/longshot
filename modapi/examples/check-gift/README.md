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

Its tests ([test/gift.test.js](test/gift.test.js)) use the fake game's `checkPlace`, `saveGame` and `loadSlot`. Run them
from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/check-gift
```
