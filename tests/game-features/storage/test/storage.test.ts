// longshot/storage: what each scope keeps, through the game's save moments (the fake game's saveGame, loadSlot, reload)
// and a restart. In the game a run only reads and writes: its storage is the mod's own on this PC, kept across runs.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "the global and profile scopes are written at the start": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const line = said(game, "storage: ")[0];
    assert.match(line, /^storage: starts \d+, keys starts, some bytes, data 1$/);
  },

  // (UNCONFIRMED in the game: save.slot() of the save Skip title screen loaded)
  "the save scope is the slot in play": async (game, assert) => {
    if (!game.isReal)   // (the fake game's playthrough has a slot once one is loaded)
      game.loadSlot(0);
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "save: ")[0], 120);
    assert.match(line, /^save: slot \d+, keys played$/);
  },

  "a save keeps it; a reload goes back to it": { fake: true, run: async (game, assert) => {
    game.loadSlot(0);
    await game.loadSave("kokiri-start");
    await game.frames(3);
    game.saveGame(0);
    const saved = game.storedData("save", 0)?.played as number;
    assert.ok(saved >= 3, `played ${saved}`);
    await game.frames(5);
    game.reload();
    await game.frames(1);
    assert.equal(game.storedData("save")?.played, saved + 1, "back to the save, and one frame played since");
    assert.ok(said(game, "save loaded: slot 0").length >= 1, game.logs.map((l) => l.text).join("; "));
  } },

  "nothing of the save on the title screen; global and profile kept": { fake: true, run: async (game, assert) => {
    await game.start();
    await game.frames(2);
    assert.equal(said(game, "save: ").length, 0);
    assert.deepEqual(game.storedData("global"), { starts: 1 });
    assert.deepEqual(game.storedData("profile"), { note: "kept per mod list" });
  } },

  "an earlier start's count is read back": { fake: true, run: async (game, assert) => {
    game.seedStorage("global", { starts: 41 }, { dataVersion: 1 });
    await game.start();
    assert.match(said(game, "storage: ")[0], /^storage: starts 42,/);
  } },
} satisfies Tests;
