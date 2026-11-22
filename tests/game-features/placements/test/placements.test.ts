// The feature tests of content.read.placements (with rules.rewards on what it read). The fake game is given made-up
// placements (ids and drops invented here); the game reads the player's own Kokiri Forest.

import type { Tests } from "@longshot/mod-tools";

const lines = (game: { logs: readonly { text: string }[] }) => game.logs.map((l) => l.text).filter((t) => t.startsWith("placements: "));

export default {
  "a map's placements with a drop, read and rewarded by id": { fake: true, run: async (game, assert) => {
    game.contentData({ placements: { KokiriForest_Child: [
      { id: "000000000000c001", actor: "Obj_TreasureBox", params: { Drop__DropActor: "Obj_Rupee_Blue" } },
      { id: "000000000000c002", actor: "Obj_Pot", params: {} },
    ] } });
    await game.start();
    await game.waitFor(() => lines(game).some((t) => t.includes("NoSuchPlace_Child")), 60);
    assert.deepEqual(lines(game), [
      "placements: KokiriForest_Child 1 with a drop",
      "placements: KokiriForest_Child kinds Obj_TreasureBox>Obj_Rupee_Blue x1",
      "placements: rewarded a Obj_TreasureBox of KokiriForest_Child",
      "placements: KokiriForest_Adult none",
      "placements: NoSuchPlace_Child none",
    ]);
    await game.frames(1);
    assert.equal(game.dropFor("000000000000c001", "Obj_Rupee_Blue"), "Item_Bomb");
  } },

  // (UNCONFIRMED in the game: content.read.placements. Kokiri Forest's map files are read and their placements with a
  // drop found: chests among them; the map the game lacks answers null. Opening the rewarded chest is the randomizer's
  // own game run: README "What a game run must confirm")
  "the game's Kokiri Forest: placements with drops, chests among them": { game: true, timeout: 1200, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.waitFor(() => lines(game).some((t) => t.includes("NoSuchPlace_Child")), 1200);
    const child = lines(game).find((t) => t.startsWith("placements: KokiriForest_Child ") && t.endsWith("with a drop"));
    assert.ok(child && Number(child.split(" ")[2]) > 0, lines(game).join("\n"));
    assert.ok(lines(game).includes("placements: NoSuchPlace_Child none"));
    assert.ok(lines(game).some((t) => t.startsWith("placements: rewarded a ")));
  } },
} satisfies Tests;
