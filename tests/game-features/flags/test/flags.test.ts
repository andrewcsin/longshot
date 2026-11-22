// Flags: the game's (Link's life is the flag PlayerStatus.Life: host/game/flags.h), the mod's own in the game's list
// (content.flag) and one bound to the ocarina (bind "ocarina.sung"), and the mod's save flags (storage.save.flags) with
// the reset at a load.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);
const LIFE = "PlayerStatus.Life";
// (the bound flag's game name, as content.ts logs it)
const sung = (game: FakeGame) => (said(game, "bound flag: ")[0] ?? "").slice("bound flag: ".length);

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

  // (UNCONFIRMED in the game: content.flag's flag in the game's list, read and written by its name)
  "the mod's own flag is in the game's list, and takes a write": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "own flag ")[0], 120);
    const name = line.split(" ")[2].replace(/:$/, "");
    assert.match(name, /^M[0-9a-f]{8}\.Seen$/);
    assert.match(line, /: 0, set true$/);
    await game.waitFor(() => game.flag(name) === 1, 60);
  },

  "a flag bound to the ocarina is in the game's list, false before any song": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const name = sung(game);
    assert.match(name, /^M[0-9a-f]{8}\.Sung$/);
    assert.equal(game.flag(name), 0);
  },

  "the bound flag is set as each song is recognised: true heard, false on the buttons": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const name = sung(game);
    game.playSong("sunsSong", { source: "microphone" });
    assert.equal(game.flag(name), 1, "set at once, before the frame: the event flow reads it as the song goes on");
    game.playSong("eponasSong");
    assert.equal(game.flag(name), 0);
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
