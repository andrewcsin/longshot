// Skip title screen's tests on the fake game (Longshot.exe mod test game/mods/skip-title; cargo test -p modtool runs
// them too): its rows and their lines in longshot_options.ini, the capture rules over its own sites, and Skip opening
// turned on and off while the game runs. The machine's own tests are machine.test.ts (the native mod's, one for one).

import type { Tests } from "longshot/testing";
import { CAPTURES, KEY, OPENING_EVENTS, RULES, SITES } from "../src/skip.js";

export default {
  "the rows are the menu's, with their keys, kept in the options file": async (game, assert) => {
    await game.frames(1);
    const skip = game.menuRow("skip_title_screen");
    const opening = game.menuRow("skip_opening");
    assert.ok(skip && opening, "both rows in the Insert menu");
    assert.deepEqual([skip!.tab, skip!.order], ["gameplay", 340]);
    assert.deepEqual([opening!.tab, opening!.order], ["gameplay", 600]);
    assert.ok(skip!.presetExempt && opening!.presetExempt, "the quality presets leave them alone");
    game.setSetting("skip_opening", true);
    await game.frames(1);
    assert.equal(game.optionsLine("skip_opening"), "1", "kept as skip_opening= in longshot_options.ini");
  },

  "the capture rules read each wait's screen at both sites": async (_game, assert) => {
    for (const site of SITES)
      assert.ok(RULES.includes(`site    = "${site}"`), site);
    assert.ok(RULES.includes('text = { at = "[wait+0xe8]&~3:ptr", max = 47 }'), "[[node + 0xe8] & ~3], 47 bytes");
    assert.deepEqual([...OPENING_EVENTS], ["Opening_Introduction", "Opening_LoadingKokiriForest"]);
  },

  "each rule's capture has a name of its own, one longshot/hooks takes": async (_game, assert) => {
    const names = [...RULES.matchAll(/capture = \{ name = "([^"]+)"/g)].map((m) => m[1]);
    assert.deepEqual(names, [...CAPTURES], "one capture a site, in SITES' order");
    assert.equal(new Set(names).size, names.length, "no name twice");
    for (const n of names)
      assert.ok(/^[a-z][A-Za-z0-9]*$/.test(n!), `${n}: a lower-case letter then letters and digits`);
  },

  "with the row on at the start, the rules are taken and the mod runs": async (game, assert) => {
    game.setSetting(KEY, true);
    await game.frames(1);
    game.fresh();
    await game.frames(5);
    assert.ok(game.started, "it started");
    assert.deepEqual(game.faults, [], "no fault");
    assert.ok(!game.logs.some((l) => l.level === "error" || /setRules|named twice/.test(l.text)),
      game.logs.map((l) => l.text).join("\n"));
  },

  "with the row off at the start, no game wait is read and nothing is pressed": async (game, assert) => {
    await game.frames(30);
    assert.equal(game.input.presses.length, 0, "no press");
    assert.ok(!game.logs.some((l) => l.text.startsWith("skip title: ") && l.text.includes("pressing A")), "no skip");
  },

  "Skip opening on and off while the game runs faults nothing": async (game, assert) => {
    game.setSetting("skip_opening", true);
    await game.frames(2);
    game.setSetting("skip_opening", false);
    await game.frames(2);
    game.setSetting("skip_opening", true);
    await game.frames(2);
    assert.ok(!game.logs.some((l) => l.level === "error"), game.logs.map((l) => l.text).join("\n"));
  },
} satisfies Tests;
