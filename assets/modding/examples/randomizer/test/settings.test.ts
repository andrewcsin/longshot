// The mod's settings read as the generator's input (src/game/input.ts), and the generator keeping them.

import type { Tests } from "@longshot/mod-tools";
import { inputOf } from "../src/game/input.js";
import { generate } from "../src/engine/index.js";
import { check } from "../src/engine/verify.js";

const of = (values: Record<string, unknown>) => inputOf((id) => values[id] ?? null);

const tests = {
  "no seed text, no input": async (_game, assert) => {
    assert.equal(of({}).input, null);
    assert.equal(of({ seed: "   " }).input, null);
  },

  "each row left at Preset changes nothing; each set is OoTR's setting": async (_game, assert) => {
    assert.deepEqual(of({ seed: "a", preset: 2 }).input, { text: "a", preset: "League S9", overrides: {}, mode: "game", race: false });
    const r = of({ seed: "a", preset: 1, bridge: 4, bridge_count: 5, ganon_bk: 7, small_keys: 5, maps: 6, songs: 4, shops: 7,
      forest: 1, door: 1, trials: 0, tricks: "logic_dc_jump, logic_man_on_roof", excluded: "none", starting: "ocarina,bow",
      custom: '{"damage_multiplier": "double"}', mode: 1, race: true }).input!;
    assert.deepEqual(r.overrides, {
      bridge: "medallions", bridge_medallions: 5, shuffle_ganon_bosskey: "medallions", shuffle_smallkeys: "keysanity",
      shuffle_map: "startwith", shuffle_compass: "startwith", shuffle_song_items: "any", shopsanity: "random",
      open_forest: "open", open_door_of_time: "open", trials: 0, allowed_tricks: ["logic_dc_jump", "logic_man_on_roof"],
      disabled_locations: [], starting_inventory: ["ocarina", "bow"], starting_equipment: [], starting_songs: [],
      damage_multiplier: "double",
    });
    assert.equal(r.overrides!.bridge, "medallions");
    assert.equal(r.overrides!.bridge_medallions, 5);
    assert.equal(r.overrides!.shuffle_smallkeys, "keysanity");
    assert.equal(r.overrides!.damage_multiplier, "double");
    assert.equal(r.mode, "full");
    assert.equal(r.race, true);
  },

  "a broken More OoTR settings is left out, and said": async (_game, assert) => {
    const r = of({ seed: "a", custom: "{nope" });
    assert.deepEqual(r.input!.overrides, {});
    assert.equal(r.problems.length, 1);
  },

  "settings are kept by the seed: keys in their dungeon, excluded locations junk, songs on songs": async (_game, assert) => {
    for (const [i, overrides] of [
      { shuffle_smallkeys: "dungeon", shuffle_bosskeys: "dungeon", disabled_locations: ["Deku Theater Mask of Truth", "KF Midos Top Left Chest", "Water Temple Longshot Chest"] },
      { shuffle_smallkeys: "keysanity", shuffle_song_items: "song", tokensanity: "all" },
      { shuffle_smallkeys: "remove", bridge: "tokens", bridge_tokens: 30, shuffle_ganon_bosskey: "on_lacs" },
    ].entries()) {
      const input = { text: `kept ${i}`, preset: "S9 Tournament", overrides, mode: "full" as const };
      const seed = generate(input);
      assert.deepEqual(check(seed, input), [], `case ${i}`);
      for (const [k, v] of Object.entries(overrides)) assert.deepEqual(seed.settings[k], v, `${k} kept`);
    }
  },

  "what the game cannot do is set back, and the seed says why": async (_game, assert) => {
    const seed = generate({ text: "x", preset: "S9 Tournament", mode: "game" });
    const said = new Map(seed.adjusted.map((a) => [a.setting, a]));
    // (what the API carries out stays: the Door of Time open by world.setState, songs on songs by an event's give)
    assert.equal(seed.settings.open_door_of_time, "open");
    assert.notEqual(seed.settings.shuffle_song_items, "any");
    // (what it does not is set back, and said: the bridge's condition, shops)
    assert.equal(seed.settings.bridge, "vanilla");
    assert.ok(seed.adjusted.length > 0 && seed.adjusted.every((a) => a.why.length > 0) && said.size > 0);
    assert.equal(seed.settings.shopsanity, "off");
    assert.equal(seed.startingAge, "child");
    assert.ok(seed.placements.filter((p) => p.kind === "shuffled").every((p) => ["Chest", "Collectable", "BossHeart", "Freestanding", "Song"].includes(p.type)));
  },
} satisfies Tests;

// (each makes whole seeds at once, hundreds of milliseconds, which no frame's 5 ms has room for in the game, where a test
// runs as a frame's listener: the fake game's only. In play the seed is made in the worker, src/worker.ts, off the frame)
export default Object.fromEntries(Object.entries(tests).map(([name, t]) =>
  [name, typeof t === "function" ? { fake: true, run: t } : { ...t, fake: true }])) as Tests;
