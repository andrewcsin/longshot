// longshot/ui: a HUD that follows the game (useGame), a window opened and closed, a button pressed. The fake game reads
// the tree (game.ui); in the game the tree is the renderer's, so there the tests check what the mod said of its mounts.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "the HUD mounts at the start, with no fault": async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(2);
    assert.deepEqual(said(game, "hud mounted"), ["hud mounted: true"]);
    assert.deepEqual(game.faults, []);
  },

  "the HUD shows Link's hearts and follows them": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(1);
    assert.equal(game.ui.text(game.ui.hud()[0]), "3 hearts");
    game.setPlayer({ life: 6 });
    await game.frames(1);
    assert.equal(game.ui.text(game.ui.hud()[0]), "1.5 hearts");
    game.toTitle();
    await game.frames(1);
    assert.equal(game.ui.text(game.ui.hud()[0]), "no Link");
  } },

  "the window opens, its button is pressed, it closes": { fake: true, run: async (game, assert) => {
    game.setFlag("features.ui.window", 0);
    await game.frames(1);
    assert.notEqual(game.ui.window("features")?.open, true, "a window starts closed");
    game.setFlag("features.ui.window", 1);
    await game.frames(2);
    assert.equal(game.ui.window("features")?.open, true);
    game.ui.press("Click");
    await game.frames(2);
    assert.ok(game.ui.text(game.ui.window("features")!.root).includes("clicks: 1"));
    game.setFlag("features.ui.window", 0);
    await game.frames(2);
    assert.deepEqual(said(game, "window open"), ["window open: true", "window open: false"]);
  } },

  // (a game flag of the test's own: the game's list has no such name, so in the game the window stays closed and the
  // test only checks the mount was refused nothing)
  "the window's switch in the game": { game: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(5);
    assert.deepEqual(said(game, "window open"), []);
    assert.deepEqual(game.faults, []);
  } },
} satisfies Tests;
