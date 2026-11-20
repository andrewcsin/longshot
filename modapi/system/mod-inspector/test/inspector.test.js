// The mod inspector's tests, run with `longshot-mod test` against the fake game (tests/test_modapi_schema.py runs them with
// the example mods). The fake game times nothing: a test sets the numbers inspect() gives (game.modStats), and reads what
// the mod's mods.control calls asked (game.controls). It trusts this mod as a system mod by its folder, modapi/system/.

/** The player presses the inspector's key (F8) once: the window opens, or closes, at that frame's end */
async function pressKey(game) {
  await game.frames(1);
  game.input.holdKey("F8");
  await game.frames(1);
  game.input.releaseKey("F8");
  await game.frames(1);
}

const windowText = (game) => game.ui.text(game.ui.window("inspector").root);

export default {
  "is a system mod, and holds mods.inspect and mods.control": async (game, assert) => {
    assert.equal(game.system, true);
    assert.ok(game.granted.has("mods.inspect") && game.granted.has("mods.control"));
  },

  "costs nothing with the window closed: no window, no UI sent": async (game, assert) => {
    await game.frames(3);
    assert.equal(game.ui.windows().length, 0);
    assert.equal(game.ui.hud().length, 0);
    assert.equal(game.ui.commits, 0);
  },

  "its key opens the window, listing every mod with its state and time; again closes it": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1.5, averageMs: 1.25, history: [0.5, 1, 1.5], heapBytes: 300 << 10 });
    await pressKey(game);
    assert.deepEqual(game.ui.windows().map((w) => w.id), ["inspector"]);
    const text = windowText(game);
    assert.ok(text.includes("Mod inspector"), text);
    assert.ok(text.includes("mooki/heart-hud") || text.includes("heart-hud"), text);
    assert.ok(text.includes("mods: 1.50 ms, 0 faults"), text);
    await pressKey(game);
    assert.equal(game.ui.windows().length, 0);
  },

  "the selected mod's details: its graph, its numbers, its faults, its log": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 3, averageMs: 2.5, maxMs: 6, history: [1, 3, 9], warnings: 4,
      lastBreakdown: "3.0 ms of CPU", claims: ["camera"], ui: { nodes: 12, ops: 40 } });
    await pressKey(game);
    const list = game.ui.find({ type: "List" });
    game.ui.click("inspector");
    game.ui.press(list, 1);   // (the second mod: the system mod is first)
    await game.frames(2);
    const text = windowText(game);
    assert.ok(text.includes("this frame 3.00 ms, over a second 2.50 ms, at most 6.00 ms"), text);
    assert.ok(text.includes("4 frames over 2 ms; holds camera"), text);
    assert.ok(text.includes("UI 12 nodes and 40 ops"), text);
    assert.ok(text.includes("Its time then: 3.0 ms of CPU"), text);
    assert.ok(game.ui.findAll({ type: "Divider" }).length >= 3, "the graph's bars");
  },

  "a native mod's time: its line in the details, and native in the corner's words": async (game, assert) => {
    game.fakeMod("mooki/native-hud", {});
    game.modStats("mooki/native-hud", { frameMs: 0.5, native: { frameMs: 0.4, averageMs: 0.375, maxMs: 1.2, sitesMs: 0.1,
      siteCalls: 312 } });
    await pressKey(game);
    const list = game.ui.find({ type: "List" });
    game.ui.click("inspector");
    game.ui.press(list, 1);
    await game.frames(2);
    const text = windowText(game);
    assert.ok(text.includes("native code: this frame 0.40 ms, over a second 0.38 ms, at most 1.20 ms; sites 0.10 ms (312 calls)"),
      text);
    assert.ok(text.includes("mods: 0.50 ms, native 0.50 ms, 0 faults"), text);
  },

  "Turn off asks the game to switch the mod, as the Mods tab would": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    await pressKey(game);
    game.ui.click("inspector");
    game.ui.press(game.ui.find({ type: "List" }), 1);
    await game.frames(2);
    game.ui.press("Turn off");
    await game.frames(1);
    assert.deepEqual(game.controls, [{ op: "setEnabled", id: "mooki/heart-hud", on: false }]);
  },

  "the corner line, with its setting on": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1.2 });
    game.setSetting("overlay", true);
    await game.frames(2);
    const [hud] = game.ui.hud();
    assert.equal(game.ui.text(hud), "mods: 1.20 ms, 0 faults");
    game.setSetting("overlay", false);
    await game.frames(2);
    assert.equal(game.ui.hud().length, 0);
  },
};
