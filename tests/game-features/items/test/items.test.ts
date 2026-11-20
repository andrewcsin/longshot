// longshot/items in both places: a grant (items.grant, as game.give makes it) told by items.granted, what Link holds
// (items.held), a place checked (items.checked: the fake game's), and the wallet's size (player.state().maxRupees).

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  // (the game reports what it added: a grant's own add is "script"; another test's bomb bag adds its 20 bombs as a
  //  "pickUp" of its own, so only this grant's line, after the call, is read)
  "a grant is given, and items.granted tells of it": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const start = game.logs.length;
    assert.equal(game.give("Item_DekuNut", 1), "queued");
    const line = await game.waitFor(() => game.logs.slice(start).map((l) => l.text)
      .find((t) => t.startsWith("granted ") && t.includes("Item_DekuNut")), 600);
    assert.match(line, /^granted \d+ x Item_DekuNut \(script\)$/);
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

  // (the wallet is the save's: kokiri-start's child holds 200, as the first game run read it, 2026-11-20)
  "maxRupees is the wallet's size": async (game, assert) => {
    await game.loadSave("kokiri-start");
    if (!game.isReal)
      game.setPlayer({ rupees: 7, maxRupees: 200 });
    const line = await game.waitFor(() => said(game, "wallet: ").at(-1)?.endsWith("/ 200") && said(game, "wallet: ").at(-1), 120);
    assert.match(line, /^wallet: \d+ \/ 200$/);
    const p = game.player();
    assert.ok(p && p.rupees <= (p.maxRupees ?? 0), "rupees within the wallet");
  },
} satisfies Tests;
