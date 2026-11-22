// The game's moments (game.frame, update, mapLoading, mapLoaded, saveWriting, paused, songPlayed), the time of day, the mod's
// timers and its lifecycle.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "frame comes before update, every frame": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "order: ")[0], 60);
    assert.match(line, /^order: fufu, frames \d+$/);
  },

  "dev mode is on in a test run": async (game, assert) => {
    await game.loadSave("kokiri-start");
    assert.equal(said(game, "dev: ").length, 1);
    if (game.isReal)   // (the game's test mode is dev mode: host/modapi/dev.c)
      assert.deepEqual(said(game, "dev: "), ["dev: true"]);
  },

  "a teleport is a map load: mapLoading then mapLoaded": { timeout: 3600, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    // (the map Link leaves is wherever the run's earlier tests left him: the tests share one playthrough)
    const from = game.state().map;
    const start = game.logs.length;
    await game.teleport("HyruleField_Child");
    await game.waitFor(() => game.logs.slice(start).some((l) => l.text.startsWith("map loaded HyruleField_Child")), 120);
    const lines = game.logs.slice(start).map((l) => l.text).filter((t) => t.startsWith("map "));
    const loading = lines.indexOf(`map loading from ${from}`);
    assert.ok(loading >= 0, lines.join("; "));
    assert.ok(lines.indexOf(`map loaded HyruleField_Child from ${from}`) > loading, lines.join("; "));
  } },

  // (UNCONFIRMED in the game: the time of day's read)
  "the time of day is read in play": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "time of day: ")[0], 120);
    const hour = Number(line.slice("time of day: ".length));
    assert.ok(hour >= 0 && hour < 24, line);
    assert.equal(Math.floor(game.state().timeOfDay ?? -1), Math.floor(hour));
  },

  "time.after, time.every and game.after": async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.waitFor(() => said(game, "game.after").length > 0 && said(game, "time.every").length > 0, 300);
    assert.deepEqual(said(game, "time.after"), ["time.after: half a second"]);
  },

  "saveWriting at the game's save": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    game.saveGame(0);
    await game.frames(2);
    assert.deepEqual(said(game, "save writing"), ["save writing"]);
  } },

  "paused: the game's pause menu": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    game.setGamePaused(true);
    await game.frames(2);
    game.setGamePaused(false);
    await game.frames(2);
    assert.deepEqual(said(game, "paused "), ["paused true (game true, mod false)", "paused false (game false, mod false)"]);
  } },

  "songPlayed: each song the ocarina recognised, and how it was played": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    game.playSong("preludeOfLight", { source: "microphone" }).playSong("scarecrowsSong");
    assert.deepEqual(said(game, "song "), [], "told at the next frame, not at once");
    await game.frames(1);
    assert.deepEqual(said(game, "song "), ["song preludeOfLight on microphone", "song scarecrowsSong on buttons"]);
    game.playSong("songOfStorms");
    await game.frames(1);
    assert.deepEqual(said(game, "sung only: "), ["sung only: preludeOfLight"], "a source filter: the sung song only");
    assert.deepEqual(said(game, "storms only: "), ["storms only: buttons"], "a song filter: that song only");
  } },

  "lifecycle.stopping when the player turns the mod off": { fake: true, run: async (game, assert) => {
    await game.start();
    await game.turnOff();
    assert.deepEqual(said(game, "stopping: "), ["stopping: disabled"]);
  } },
} satisfies Tests;
