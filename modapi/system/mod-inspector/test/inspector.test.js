// The mod inspector's tests, run with `longshot-mod test` against the fake game (tests/test_modapi_schema.py runs them with
// the example mods). The fake game times nothing: a test sets the numbers inspect() gives (game.modStats, a stand-in's
// log lines too), and reads what the mod's mods.control calls asked (game.controls). It trusts this mod as a system mod
// by its folder, modapi/system/.

/** The player presses the inspector's key (F8) once: the window opens, or closes, at that frame's end */
async function pressKey(game) {
  await game.frames(1);
  game.input.holdKey("F8");
  await game.frames(1);
  game.input.releaseKey("F8");
  await game.frames(1);
}

/** Opens the window and gives it the input, as the player clicking it */
async function open(game) {
  await pressKey(game);
  game.ui.click("inspector");
}

const windowText = (game) => game.ui.text(game.ui.window("inspector").root);
const listText = (game) => game.ui.text(game.ui.find({ type: "List" }));
/** Shows a tab: 0 Overview, 1 Mod, 2 Log, 3 Frame */
async function tab(game, i) {
  game.ui.change(game.ui.find({ type: "Tabs" }), i);
  await game.frames(1);
}
/** Chooses the Overview's row i (0: the inspector itself, the system mods first): its Mod tab */
async function choose(game, i) {
  game.ui.press(game.ui.find({ type: "List" }), i);
  await game.frames(2);
}

const ramp = (n, f) => Array.from({ length: n }, (_v, i) => f(i));
const BREAKDOWN = "9.1 ms of CPU, 14.8 ms on the wall clock: the API's calls 9.8 ms (12, the most actors.list 7.5 ms in 3), "
  + "the garbage collector 1.0 ms (2 runs), its own JavaScript ~4.0 ms; 3 major page faults";

export default {
  "is a system mod, and holds mods.inspect, mods.control and its storage": async (game, assert) => {
    assert.equal(game.system, true);
    assert.ok(game.granted.has("mods.inspect") && game.granted.has("mods.control") && game.granted.has("storage"));
  },

  "costs nothing with the window closed: no window, no UI sent, nothing stored": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    await game.frames(60);
    assert.equal(game.ui.windows().length, 0);
    assert.equal(game.ui.hud().length, 0);
    assert.equal(game.ui.commits, 0);
    assert.equal((game.storedData("global") ?? {}).view, undefined);
  },

  "its key opens the Overview, a row a mod with its state and times and a totals row; again closes it": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1.5, averageMs: 1.25, maxMs: 9, history: [0.5, 1, 1.5], heapBytes: 300 << 10,
      faults: 1, warnings: 4 });
    await pressKey(game);
    assert.deepEqual(game.ui.windows().map((w) => w.id), ["inspector"]);
    const text = windowText(game);
    assert.ok(text.includes("mods: 1.50 ms, 1 fault"), text);
    for (const t of ["Overview", "Mod", "Log", "Frame"])
      assert.equal(game.ui.findAll({ type: "Tab", title: t }).length, 1, `the ${t} tab`);
    const rows = listText(game);
    assert.ok(rows.includes("mooki/heart-hud") && rows.includes("running"), rows);
    assert.ok(rows.includes("1.50 ms") && rows.includes("1.25 ms") && rows.includes("9.00 ms"), rows);
    assert.ok(rows.includes("1 / 4") && rows.includes("300 KB"), rows);
    assert.ok(text.includes("All 2 mods, 2 running"), text);
    assert.equal(game.ui.findAll({ type: "Canvas" }).length, 0, "only the tab shown has its content");
    await pressKey(game);
    assert.equal(game.ui.windows().length, 0);
  },

  "a column's header sorts the table, again turns it round, again is the load order": async (game, assert) => {
    game.fakeMod("mooki/aaa", {});
    game.fakeMod("mooki/bbb", {});
    game.modStats("mooki/aaa", { frameMs: 1, averageMs: 1 });
    game.modStats("mooki/bbb", { frameMs: 3, averageMs: 3 });
    await open(game);
    const order = () => {
      const t = listText(game);
      return ["Mod inspector", "mooki/aaa", "mooki/bbb"].map((n) => [n, t.indexOf(n)]).sort((a, b) => a[1] - b[1])
        .map((x) => x[0]);
    };
    assert.deepEqual(order(), ["Mod inspector", "mooki/aaa", "mooki/bbb"]);
    game.ui.press("1 s");
    await game.frames(1);
    assert.deepEqual(order(), ["mooki/bbb", "mooki/aaa", "Mod inspector"]);
    game.ui.press("1 s (most)");
    await game.frames(1);
    assert.deepEqual(order(), ["Mod inspector", "mooki/aaa", "mooki/bbb"]);
    game.ui.press("1 s (least)");
    await game.frames(1);
    assert.ok(game.ui.query("1 s"), "the load order again");
    game.ui.press("Mod");
    await game.frames(1);
    game.ui.press("Mod (least)");
    await game.frames(1);
    assert.deepEqual(order(), ["mooki/bbb", "mooki/aaa", "Mod inspector"]);
    assert.ok(game.ui.query("Mod (most)"));
  },

  "choosing a row shows its Mod tab: its numbers, its claims, its UI": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 3, averageMs: 2.5, maxMs: 6, history: [1, 3, 9], warnings: 4,
      claims: ["camera"], ui: { nodes: 12, ops: 40 }, heapBytes: 2 << 20, gcMs: 0.5, gcRuns: 7, subscriptions: 5 });
    await open(game);
    await choose(game, 1);
    assert.equal(game.ui.find({ type: "Tabs" }).props.selected, 1);
    const text = windowText(game);
    for (const s of ["mooki/heart-hud", "3.00 ms", "2.50 ms", "6.00 ms", "38% of 8 ms", "2.0 MB of 64.0 MB", "0.50 ms, 7 runs",
      "12 nodes, 40 ops", "camera", "Frames over 2 ms", "the slowest of the last 3: 9.00 ms, the newest"])
      assert.ok(text.includes(s), `${s} in: ${text}`);
  },

  "the graph: a bar a frame, the budget lines, the frame marked; within its commands' cap": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1, history: ramp(120, (i) => (i === 100 ? 12 : 0.5 + (i % 7) * 0.5)) });
    await open(game);
    await choose(game, 1);
    let draw = game.ui.canvas();
    const rects = draw.filter((c) => c.op === "rect"), lines = draw.filter((c) => c.op === "line");
    assert.equal(rects.length, 121, "the plot and 120 bars");
    assert.ok(draw.length <= 132, `${draw.length} commands`);
    assert.equal(rects.filter((r) => r.fill === "danger").length, 1, "the 12 ms frame, past a callback's budget");
    for (const label of ["warning 2 ms", "callback 5 ms", "fault 8 ms"])
      assert.ok(draw.some((c) => c.op === "text" && c.text === label), label);
    assert.equal(lines.length, 4, "three budget lines and the cursor");
    game.ui.press("Slowest");
    await game.frames(1);
    assert.ok(windowText(game).includes("19 frames ago: 12.0 ms"), windowText(game));
    draw = game.ui.canvas();
    assert.ok(draw.some((c) => c.op === "text" && c.text === "12.0 ms"), "the marked frame's value");
    game.ui.change({ type: "Slider", label: "Frames ago" }, 3);
    await game.frames(1);
    assert.ok(windowText(game).includes("3 frames ago: "), windowText(game));
  },

  "where the time of its last fault for time went, as bars": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { lastBreakdown: BREAKDOWN, lastFault: "the frame: its script ran 9.1 ms in one frame" });
    await open(game);
    await choose(game, 1);
    const text = windowText(game);
    for (const s of ["9.10 ms of CPU, 14.8 ms on the wall clock; 3 major page faults", "actors.list (3 calls)", "7.50 ms",
      "the API's other calls (9)", "2.30 ms", "the garbage collector (2 runs)", "1.00 ms", "its own JavaScript", "4.00 ms",
      "Last fault: the frame: its script ran 9.1 ms in one frame"])
      assert.ok(text.includes(s), `${s} in: ${text}`);
    assert.equal(game.ui.findAll({ type: "Progress" }).length, 4, "a bar a part");
  },

  "a breakdown it cannot read is shown as it is": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { lastBreakdown: "3.0 ms of CPU" });
    await open(game);
    await choose(game, 1);
    assert.ok(game.ui.query("3.0 ms of CPU"), windowText(game));
  },

  "its log, with level colours and a filter": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { logs: [{ frame: 10, level: "debug", text: "tick" },
      { frame: 11, level: "info", text: "hello" }, { frame: 12, level: "error", text: "boom" }] });
    await open(game);
    await choose(game, 1);
    assert.equal(game.ui.find("10  debug: tick").props.color, "muted");
    assert.equal(game.ui.find("11  hello").props.color, "ink");
    assert.equal(game.ui.find("12  error: boom").props.color, "danger");
    game.ui.change({ type: "Choice", label: "Show" }, 3);
    await game.frames(2);
    assert.equal(game.ui.query("11  hello"), null);
    assert.ok(game.ui.query("12  error: boom"));
    assert.equal(game.storedData("global").view.level, 3, "the filter is kept");
  },

  "Turn off asks the game to switch the mod, as the Mods tab would; never the inspector's own": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    await open(game);
    await choose(game, 0);
    assert.equal(game.ui.query("Turn off"), null, "the inspector cannot turn itself off");
    await tab(game, 0);
    await choose(game, 1);
    game.ui.press("Turn off");
    await game.frames(1);
    assert.deepEqual(game.controls, [{ op: "setEnabled", id: "mooki/heart-hud", on: false }]);
    assert.equal(game.ui.query("Reload"), null, "Reload only in dev mode");
  },

  "Restart for a mod stopped by its faults": async (game, assert) => {
    const mod = game.fakeMod("mooki/heart-hud", {});
    await game.frames(1);
    mod.stop();
    await open(game);
    await choose(game, 1);
    assert.ok(windowText(game).includes("stopped by faults"), windowText(game));
    game.ui.press("Restart");
    await game.frames(1);
    assert.deepEqual(game.controls, [{ op: "restart", id: "mooki/heart-hud" }]);
  },

  "the Mod tab's picker moves to another mod": async (game, assert) => {
    game.fakeMod("mooki/aaa", {});
    game.fakeMod("mooki/bbb", {});
    await open(game);
    await choose(game, 1);
    game.ui.change({ type: "Choice", label: "Mod" }, 2);
    await game.frames(2);
    assert.ok(windowText(game).includes("mooki/bbb"), windowText(game));
    assert.equal(game.storedData("global").view.mod, "mooki/bbb");
  },

  "the Log tab: every mod's lines by frame, filtered by mod and level": async (game, assert) => {
    game.fakeMod("mooki/aaa", {});
    game.fakeMod("mooki/bbb", {});
    game.modStats("mooki/aaa", { logs: [{ frame: 5, level: "info", text: "a1" }, { frame: 9, level: "warn", text: "a2" }] });
    game.modStats("mooki/bbb", { logs: [{ frame: 7, level: "error", text: "b1" }] });
    await open(game);
    await tab(game, 2);
    const t = listText(game);
    assert.ok(t.indexOf("a1") < t.indexOf("b1") && t.indexOf("b1") < t.indexOf("a2"), t);
    assert.ok(game.ui.query("7  [mooki/bbb]  error: b1"), t);
    game.ui.change({ type: "Choice", label: "Mod" }, 3);   // (All mods, the inspector, aaa, bbb)
    await game.frames(1);
    assert.ok(game.ui.query("7  error: b1") && !listText(game).includes("a1"), listText(game));
    game.ui.change({ type: "Choice", label: "Mod" }, 0);
    game.ui.change({ type: "Choice", label: "Show" }, 2);
    await game.frames(1);
    assert.ok(!listText(game).includes("a1") && listText(game).includes("a2"), listText(game));
  },

  "the Frame tab stacks the mods' frames, with each one's share of the marked frame": async (game, assert) => {
    for (let i = 0; i < 9; i++) {
      game.fakeMod(`mooki/m${i}`, {});
      game.modStats(`mooki/m${i}`, { frameMs: 0.1 * (i + 1), averageMs: 0.1 * (i + 1), history: ramp(120, () => 0.1 * (i + 1)) });
    }
    await open(game);
    await tab(game, 3);
    const draw = game.ui.canvas();
    assert.equal(draw.filter((c) => c.op === "rect").length - 1, 7 * 120,
      "six mods by name and the others together, a bar each a frame");
    assert.ok(draw.length <= 7 * 120 + 16, `${draw.length} commands`);
    const text = windowText(game);
    assert.ok(text.includes("mooki/m8") && text.includes("3 other mods"), text);
    assert.ok(text.includes("The newest frame: the mods' scripts 4.50 ms together"), text);
    assert.ok(draw.some((c) => c.op === "text" && c.text === "all mods' warning 4 ms"), "the all-mods warning");
  },

  "it keeps its tab, size and sort, and opens with them again": async (game, assert) => {
    game.seedStorage("global", { view: { tab: 2, size: 2, sort: "heapBytes", desc: true, future: 1 } });
    await open(game);
    assert.equal(game.ui.window("inspector").root.props.width, 1400);
    assert.equal(game.ui.find({ type: "Tabs" }).props.selected, 2);
    await tab(game, 0);
    assert.ok(game.ui.query("Heap (most)"), "the sort kept");
    game.ui.change({ type: "Choice", label: "Size" }, 0);
    await game.frames(2);
    assert.equal(game.ui.window("inspector").root.props.width, 920);
    const kept = game.storedData("global").view;
    assert.equal(kept.tab, 0);
    assert.equal(kept.size, 0);
    assert.equal(kept.sort, "heapBytes");
  },

  "it reads the numbers four times a second, and Pause holds them": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1 });
    await open(game);
    assert.ok(listText(game).includes("1.00 ms"), listText(game));
    game.modStats("mooki/heart-hud", { frameMs: 2 });
    await game.frames(16);
    assert.ok(listText(game).includes("2.00 ms"), listText(game));
    game.ui.press("Pause");
    await game.frames(1);
    game.modStats("mooki/heart-hud", { frameMs: 3 });
    await game.frames(32);
    assert.ok(listText(game).includes("2.00 ms") && windowText(game).includes("(paused)"), listText(game));
    game.ui.press("Resume");
    await game.frames(16);
    assert.ok(listText(game).includes("3.00 ms"), listText(game));
  },

  "a native mod's time: its section in the Mod tab, and native in the corner's words": async (game, assert) => {
    game.fakeMod("mooki/native-hud", {});
    game.modStats("mooki/native-hud", { frameMs: 0.5, native: { frameMs: 0.4, averageMs: 0.375, maxMs: 1.2, sitesMs: 0.1,
      siteCalls: 312, totalMs: 40 } });
    await open(game);
    await choose(game, 1);
    const text = windowText(game);
    assert.ok(text.includes("native code: this frame 0.40 ms, over a second 0.38 ms, at most 1.20 ms; sites 0.10 ms (312 calls)"),
      text);
    assert.ok(text.includes("40.0 ms since it started"), text);
    assert.ok(text.includes("mods: 0.50 ms, native 0.50 ms, 0 faults"), text);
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
