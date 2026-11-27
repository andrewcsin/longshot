// Grass's tests in the real game (python -I scripts/dev.py game-tests game/mods/grass): Grass distance's factor
// follows the setting on the five scaled words, none at Game's; the turf's rows are its, kept in the options file. They
// need grass's own Rust code running, which the fake game of `Longshot.exe mod test` has not (it holds the built-in Rust
// mods' manifests, not their code): there they are reported skipped. What runs without the game is the crate's own
// tests (src/tests.rs: the reach, the hooks, the rows and their locks; src/turf/tests.rs: the turf's guest edits).

import type { Tests } from "longshot/testing";

const WORDS = [
  ["383a566958350efe", 75, false],
  ["43ec86f35fd937b9", 46, true],
  ["43ec86f35fd937b9", 47, true],
  ["8a8304edb7bdf4bf", 46, true],
  ["8a8304edb7bdf4bf", 47, true],
];

export default {
  "Grass distance's factor follows the setting": { game: true, run: async (game, assert) => {
    await game.frames(2);
    assert.deepEqual(game.faults, [], "no fault");
    assert.ok(game.menuRow("grass_distance"), "its row in the Insert menu");
    assert.equal(game.setting("grass_distance"), 0);
    assert.deepEqual(game.gfx.constants, [], "Game's: no hook, nothing copied");
    for (const [choice, factor] of [[3, 4], [1, 2], [2, 3]]) {
      game.setSetting("grass_distance", choice);
      await game.frames(2);
      const mine = game.gfx.constants.filter((c) => c.owner === "system/grass");
      assert.deepEqual(
        mine.map((c) => [c.program, c.word, c.reciprocal]).sort(),
        [...WORDS].sort(),
        `${factor}x: the radius and both programs' fades: ${JSON.stringify(game.gfx.constants)} ${JSON.stringify(game.faults)}`,
      );
      assert.ok(mine.every((c) => c.buffer === 3 && c.factor === factor), `${factor}x: each word's factor`);
    }
    assert.equal(game.optionsLine("grass_distance"), "2", "kept in longshot_options.ini");
    game.setSetting("grass_distance", 0);
    await game.frames(2);
    assert.deepEqual(game.gfx.constants, [], "Game's again: the hooks released");
    assert.deepEqual(game.faults, [], "still no fault");
  } },

  "the simulated turf's rows are the mod's": { game: true, run: async (game, assert) => {
    await game.frames(2);
    for (const key of [
      "sim_turf_global_multipliers",
      "sim_turf_fade_start_multiplier",
      "sim_turf_density_multiplier",
      "sim_turf_minimum_blades_multiplier",
      "sim_turf_far_power_multiplier",
      "sim_turf_fade_start",
      "sim_turf_density",
      "sim_turf_minimum_blades",
      "sim_turf_far_power",
      "sim_turf_reset_area",
    ]) {
      assert.ok(game.menuRow(key), `${key}: a row`);
    }
    assert.equal(game.setting("sim_turf_density_multiplier"), 10, "1.0x");
    assert.equal(game.menuRow("sim_turf_density_multiplier")?.text, "1.0x", "shown scaled: kept in tenths");
    assert.equal(game.menuRow("sim_turf_fade_start_multiplier")?.locked, "", "a multiplier is never locked");
    // (before an area with simulated turf: the area's rows and Reset are locked, with why)
    for (const key of ["sim_turf_fade_start", "sim_turf_density", "sim_turf_minimum_blades", "sim_turf_far_power",
      "sim_turf_reset_area"])
      assert.equal(game.menuRow(key)?.locked, "Visit an area with simulated turf to tune it.",
        `${key}: locked: ${JSON.stringify(game.menuRow(key))}`);
    game.setSetting("sim_turf_global_multipliers", true);
    game.setSetting("sim_turf_density_multiplier", 20);
    await game.frames(1);
    assert.equal(game.optionsLine("sim_turf_density_multiplier"), "20", "kept in longshot_options.ini");
    assert.deepEqual(game.faults, [], "no fault with no turf in the area");
  } },
} satisfies Tests;
