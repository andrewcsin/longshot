// longshot/items in both places: a grant (items.grant, as game.give makes it) told by items.granted, what Link holds
// (items.held), a place checked (items.checked: the fake game's), and the wallet's size (player.state().maxRupees).

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  // (UNCONFIRMED in the game: the grant given to a new save's Link, who has no bomb bag yet)
  "a grant is given, and items.granted tells of it": async (game, assert) => {
    await game.loadSave("kokiri-start");
    assert.equal(game.give("Item_Bomb", 1), "queued");
    const line = await game.waitFor(() => said(game, "granted ").find((t) => t.includes("Item_Bomb")), 600);
    assert.match(line, /^granted 1 x Item_Bomb \(\w+\)$/);
  },

  "items.held follows the pouch": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    game.setHeld("Item_Bomb", 3);
    await game.frames(2);
    game.setHeld("Item_Bomb", 5);
    await game.frames(2);
    assert.deepEqual(said(game, "bombs held: ").slice(-2), ["bombs held: 3", "bombs held: 5"]);
  } },

  "items.held reads in the game": { game: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "bombs held: ")[0], 120);
    assert.match(line, /^bombs held: (null|\d+)$/);
  } },

  "a place checked is told once, with its map": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    game.checkPlace("00a1b2c3d4e5f607");
    game.checkPlace("0123456789abcdef", { resets: true });
    await game.frames(2);
    assert.deepEqual(said(game, "checked "), ["checked KokiriForest_Child/00a1b2c3d4e5f607",
      "checked KokiriForest_Child/0123456789abcdef (resets)"]);
  } },

  // (UNCONFIRMED in the game: 99 is the child's wallet the opening gives)
  "maxRupees is the wallet's size": async (game, assert) => {
    await game.loadSave("kokiri-start");
    if (!game.isReal)
      game.setPlayer({ rupees: 7, maxRupees: 99 });
    const line = await game.waitFor(() => said(game, "wallet: ").at(-1)?.endsWith("/ 99") && said(game, "wallet: ").at(-1), 120);
    assert.match(line, /^wallet: \d+ \/ 99$/);
    const p = game.player();
    assert.ok(p && p.rupees <= (p.maxRupees ?? 0), "rupees within the wallet");
  },
} satisfies Tests;
