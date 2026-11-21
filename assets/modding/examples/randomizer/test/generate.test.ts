// The generator alone (no game): the same seed text gives the same seed, every preset's seeds are beatable by the
// solver, settings are respected and hints are true. These run in the fake game's runner (and in the game's test
// mode too: they use no game).

import type { Tests } from "@longshot/mod-tools";
import { generate, PRESETS_OFFERED, type Seed, type SeedInput } from "../src/engine/index.js";
import { check } from "../src/engine/verify.js";

const run = (input: SeedInput): Seed => generate(input);

export default {
  "the same text and settings give the same seed; another text another": async (_game, assert) => {
    const a = run({ text: "My Race Seed", preset: "S9 Tournament", mode: "full" });
    const b = run({ text: "My Race Seed", preset: "S9 Tournament", mode: "full" });
    const c = run({ text: "My Race Seed!", preset: "S9 Tournament", mode: "full" });
    assert.equal(a.digest, b.digest);
    assert.deepEqual(a.icons, b.icons);
    assert.deepEqual(a.placements, b.placements);
    assert.deepEqual(a.hints, b.hints);
    assert.notEqual(a.digest, c.digest);
    assert.notDeepEqual(a.placements, c.placements);
  },

  "a seed is the same whatever was made before it in the same session": async (_game, assert) => {
    const a = run({ text: "order", preset: "S9 Tournament", mode: "full" });
    run({ text: "something else", preset: "Hell Mode", mode: "full" });
    const b = run({ text: "order", preset: "S9 Tournament", mode: "full" });
    assert.deepEqual(b.placements, a.placements);
    assert.deepEqual(b.hints, a.hints);
  },

  "settings are part of the seed: the same text with other settings is another seed": async (_game, assert) => {
    const a = run({ text: "x", preset: "S9 Tournament", mode: "full" });
    const b = run({ text: "x", preset: "League S9", mode: "full" });
    assert.notEqual(a.digest, b.digest);
    assert.notDeepEqual(a.icons.join(), "");
  },

  "every offered preset's seeds are beatable, in full mode and in the game's": async (_game, assert) => {
    const n = 3;
    for (const preset of PRESETS_OFFERED)
      for (const mode of ["full", "game"] as const)
        for (let i = 0; i < n; i++) {
          let seed: Seed;
          try { seed = run({ text: `sweep-${preset}-${i}`, preset, mode }); }
          catch (e) { throw new Error(`${preset} ${mode} ${i}: ${(e as Error).message}`); }
          const problems = check(seed, { text: seed.text, preset, mode });
          assert.deepEqual(problems, [], `${preset} ${mode} ${i}`);
        }
  },
} satisfies Tests;
