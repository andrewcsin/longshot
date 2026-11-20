// longshot/audio: a mod's sound decoded from its folder, voices played, placed and changed. The fake game records the
// voices (game.audio); in the game the mixer plays them (heard or not, the voices' calls answer the same).

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  // (UNCONFIRMED in the game: the decoding thread and the mixer, with the game's sound on)
  "the mod's sound decodes, and its voices play and change": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const ready = await game.waitFor(() => said(game, "sound: ready")[0], 300);
    assert.match(ready, /^sound: ready 0\.\d\d s$/);
    assert.deepEqual(await game.waitFor(() => said(game, "voices: ")[0], 60), "voices: true true");
    assert.deepEqual(said(game, "changed: "), ["changed: true true true"]);
  },

  "the voices as the game was asked for them": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(3);
    assert.equal(game.audio.plays.length, 2);
    const [plain, placed] = game.audio.plays;
    assert.equal(plain.sound, "sounds/chime.ogg");
    assert.equal(plain.at, null);
    assert.ok(placed.at !== null);
    const v = game.audio.voices.find((x) => x.pan !== 0);
    assert.ok(v && Math.abs(v.volume - 0.25) < 1e-9 && Math.abs(v.pitch - 1.2) < 1e-9, JSON.stringify(game.audio.voices));
  } },

  "the Mods tab's Sound volume scales the mod's voices": { fake: true, run: async (game, assert) => {
    game.audio.setSoundVolume(50);
    await game.loadSave("kokiri-start");
    await game.frames(3);
    assert.equal(game.audio.soundGain, 0.25);
  } },
} satisfies Tests;
