// Flags: the game's (Link's life is the flag PlayerStatus.Life: host/game/flags.h), the mod's own in the game's list
// (content.flag), and the mod's save flags (storage.save.flags) with the reset at a load.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);
const LIFE = "PlayerStatus.Life";

export default {
  "game.flags reads and writes Link's life, and flagChanged tells of it": async (game, assert) => {
    if (!game.isReal)
      game.setFlag(LIFE, 12);
    await game.loadSave("kokiri-start");
    assert.deepEqual(await game.waitFor(() => said(game, "game flags: ")[0], 60), `game flags: has ${LIFE} true, 12`);
    game.setFlag(LIFE, 8);
    await game.waitFor(() => said(game, `changed ${LIFE}`).length > 0, 60);
    assert.deepEqual(said(game, `changed ${LIFE}`), [`changed ${LIFE}: 12 -> 8`]);
    assert.equal(game.flag(LIFE), 8);
    game.setFlag(LIFE, 12);
    await game.frames(2);
  },

  // (content.flag's flag in the game's list, read, written and watched by its id, ":Seen")
  "the mod's own flag is in the game's list, and takes a write by its id": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "own flag ")[0], 120);
    assert.equal(line, "own flag :Seen: 0, set true");
    const changed = await game.waitFor(() => said(game, "own changed ")[0], 60);
    const name = changed.split(" ")[2].replace(/:$/, "");
    assert.match(name, /^M[0-9a-f]{8}\.Seen$/, "flagChanged tells the game name of a flag named by its id");
    assert.match(changed, /: 0 -> 1$/);
    assert.equal(game.flag(name), 1);
  },

  "a name with a colon that is no declaration's id is refused": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.waitFor(() => said(game, "own flag ")[0], 120);
    assert.deepEqual(said(game, "bad ref: "), ["bad ref: UnknownNameError, false"]);
  } },

  // (UNCONFIRMED in the game: the reset at a load. A run never saves, so what "touched" read at the save's load is the
  // slot's value: 0, though the run before set it to 1 after the load)
  "save flags: read at the load from the slot, set in play": async (game, assert) => {
    if (!game.isReal)
      game.loadSlot(0);
    await game.loadSave("kokiri-start");
    const load = await game.waitFor(() => said(game, "save flags at load: ")[0], 120);
    assert.match(load, /^save flags at load: loads \d+, touched 0$/);
    assert.deepEqual(await game.waitFor(() => said(game, "save flags: ")[0], 60), "save flags: loads,touched, touched 1");
  },

  "save flags go back to the slot's values when the game reads it again": { fake: true, run: async (game, assert) => {
    game.loadSlot(0);
    await game.loadSave("kokiri-start");
    await game.frames(2);
    assert.deepEqual(game.storedFlags(), { loads: 1, touched: 1 });
    game.reload();
    await game.frames(1);
    assert.equal(said(game, "save flags at load: ").at(-1), "save flags at load: loads 0, touched 0");
    game.saveGame(0);
    game.loadSlot(0);
    await game.frames(2);
    assert.match(said(game, "save flags at load: ").at(-1)!, /touched 1$/);
  } },
} satisfies Tests;
