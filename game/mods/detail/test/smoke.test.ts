// Graphics detail's smoke test, on the fake game (Longshot.exe mod test game/mods/detail): it starts with no fault, and
// its settings read back as set and are kept in the options file. Its hooks are the Rust crate's tests (src/tests.rs).

import type { Tests } from "longshot/testing";

export default {
  "it starts, and its settings read back as set": async (game, assert) => {
    await game.frames(2);
    assert.deepEqual(game.faults, [], "no fault");
    assert.ok(game.menuRow("lod_distance"), "its row in the Insert menu");
    // (each row at Game's: Switch 2 (Default)'s picture)
    assert.equal(game.setting("lod_distance"), 2);
    assert.equal(game.setting("foliage_distance"), 2);
    assert.equal(game.setting("ambient_occlusion"), 3);
    assert.equal(game.setting("bloom_quality"), 3);
    assert.equal(game.setting("depth_of_field"), 2);
    assert.equal(game.setting("water_reflections"), 2);
    assert.equal(game.setting("reflection_probes"), 3);
    assert.equal(game.setting("volumetric_fog"), 2);
    assert.equal(game.setting("particle_density"), 3);
    game.setSetting("ambient_occlusion", 0);
    game.setSetting("particle_density", 1);
    await game.frames(3);
    assert.equal(game.setting("ambient_occlusion"), 0);
    assert.equal(game.optionsLine("ambient_occlusion"), "0", "kept in longshot_options.ini");
    assert.equal(game.setting("particle_density"), 1);
    assert.deepEqual(game.faults, [], "still no fault");
  },
} satisfies Tests;
