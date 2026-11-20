// The mod inspector's tests, run with `longshot-mod test` against the fake game (tests/test_modapi_schema.py runs them with
// the example mods). The fake game times nothing: a test sets the numbers inspect() gives (game.modStats, a stand-in's
// log lines too), and reads what the mod's mods.control calls asked (game.controls). It trusts this mod as a system mod
// by its folder, modapi/system/. TypeScript, compiled on the fly by `longshot-mod test`, as src/ is.

import type { DrawCommand, FakeGame, Tests } from "@longshot/mod-tools";

/** The player presses the inspector's key (F8) once: the window opens, or closes, at that frame's end */
async function pressKey(game: FakeGame): Promise<void> {
  await game.frames(1);
  game.input.holdKey("F8");
  await game.frames(1);
  game.input.releaseKey("F8");
  await game.frames(1);
}

/** Opens the window and gives it the input, as the player clicking it */
async function open(game: FakeGame): Promise<void> {
  await pressKey(game);
  game.ui.click("inspector");
}

const windowText = (game: FakeGame): string => game.ui.text(game.ui.window("inspector")?.root);
const listText = (game: FakeGame): string => game.ui.text(game.ui.find({ type: "List" }));
const windowProps = (game: FakeGame): Readonly<Record<string, unknown>> => game.ui.window("inspector")?.root.props ?? {};
const stored = (game: FakeGame): Record<string, unknown> =>
  ((game.storedData("global") ?? {}) as Record<string, Record<string, unknown>>).view ?? {};
const texts = (draw: DrawCommand[]): string[] => draw.flatMap((c) => (c.op === "text" ? [c.text] : []));
/** Shows a tab: 0 Overview, 1 Mod, 2 Log, 3 Frame */
async function tab(game: FakeGame, i: number): Promise<void> {
  game.ui.change(game.ui.find({ type: "Tabs" }), i);
  await game.frames(1);
}
/** Chooses the Overview's row i (0: the inspector itself, the system mods first): its Mod tab */
async function choose(game: FakeGame, i: number): Promise<void> {
  game.ui.press(game.ui.find({ type: "List" }), i);
  await game.frames(2);
}

const ramp = (n: number, f: (i: number) => number): number[] => Array.from({ length: n }, (_v, i) => f(i));
const SLOW = { frame: 40, faulted: true, cpuMs: 9.1, wallMs: 14.8, apiMs: 9.8, apiCalls: 12,
  calls: [{ name: "actors.list", ms: 7.5, count: 3 }, { name: "game.flags.get", ms: 1.5, count: 8 }], gcMs: 1, gcRuns: 2,
  ownMs: 4, pageFaults: 3 };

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
    assert.equal(stored(game).tab, undefined);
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
      return ["Mod inspector", "mooki/aaa", "mooki/bbb"].map((n) => ({ n, at: t.indexOf(n) })).sort((a, b) => a.at - b.at)
        .map((x) => x.n);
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

  "the mouse over the graph reads the frame under it; a click marks it; leaving takes the reading away": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1, history: ramp(120, (i) => (i === 100 ? 12 : 1)) });
    await open(game);
    await choose(game, 1);
    const canvas = game.ui.find({ type: "Canvas" });
    const w = Number(canvas.props.width);
    const xOf = (ago: number): number => 52 + (119 - ago + 0.5) * ((w - 52) / 120);   // (the middle of that frame's bar)
    game.ui.pointer(canvas, { x: xOf(19), y: 100 });
    await game.frames(1);
    assert.ok(texts(game.ui.canvas()).includes("19 frames ago: 12.0 ms"), texts(game.ui.canvas()).join(" | "));
    assert.equal(game.ui.canvas().filter((c) => c.op === "line").length, 5, "the budget lines, the mark and the hover");
    game.ui.pointer(canvas, { x: xOf(5), y: 100, kind: "down" });
    await game.frames(1);
    assert.ok(windowText(game).includes("5 frames ago: 1.00 ms"), "a click marks the frame: " + windowText(game));
    game.ui.pointer(canvas, { x: 0, y: 0, kind: "leave" });
    await game.frames(1);
    assert.ok(!texts(game.ui.canvas()).some((t) => t.includes("frames ago")), texts(game.ui.canvas()).join(" | "));
    game.ui.clickOutside();
    assert.throws(() => game.ui.pointer(canvas, { x: 60, y: 60 }), /not in the window with the input/);
  },

  "where the time of its last slow frame went, as bars: inspect()'s lastSlow": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { lastSlow: SLOW, lastFault: "the frame: its script ran 9.1 ms in one frame" });
    await open(game);
    await choose(game, 1);
    const text = windowText(game);
    assert.ok(game.ui.query({ type: "Section", title: "Its last slow frame (frame 40, a fault for time)" }), String(game.ui));
    for (const s of ["9.10 ms of CPU, 14.8 ms on the wall clock; 3 major page faults", "actors.list (3 calls)", "7.50 ms",
      "game.flags.get (8 calls)", "1.50 ms", "the API's other calls (1)", "0.80 ms", "the garbage collector (2 runs)", "1.00 ms",
      "its own JavaScript", "4.00 ms", "Last fault: the frame: its script ran 9.1 ms in one frame"])
      assert.ok(text.includes(s), `${s} in: ${text}`);
    assert.equal(game.ui.findAll({ type: "Progress" }).length, 5, "a bar a part");
  },

  "a slow frame only warned about, without page faults counted, and none before one": async (game, assert) => {
    game.fakeMod("mooki/aaa", {});
    game.fakeMod("mooki/bbb", {});
    game.modStats("mooki/aaa", { lastSlow: { cpuMs: 3, calls: [], pageFaults: null } });
    await open(game);
    await choose(game, 1);
    const text = windowText(game);
    assert.ok(game.ui.findAll({ type: "Section" }).some((n) => String(n.props.title).endsWith("over the warning)")),
      String(game.ui));
    assert.ok(text.includes("major page faults not counted here")
      && text.includes("the garbage collector (0 runs)") && text.includes("its own JavaScript"), text);
    await tab(game, 0);
    await choose(game, 2);
    assert.ok(!game.ui.findAll({ type: "Section" }).some((n) => String(n.props.title).startsWith("Its last slow frame")),
      String(game.ui));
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
    assert.equal(stored(game).level, 3, "the filter is kept");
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
    assert.equal(stored(game).mod, "mooki/bbb");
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

  "it keeps its tab, size and sort, and opens with them again (0.2.0's size index too)": async (game, assert) => {
    game.seedStorage("global", { view: { tab: 2, size: 2, sort: "heapBytes", desc: true, future: 1 } });
    await open(game);
    assert.equal(windowProps(game).width, 1400);
    assert.equal(game.ui.find({ type: "Tabs" }).props.selected, 2);
    await tab(game, 0);
    assert.ok(game.ui.query("Heap (most)"), "the sort kept");
    game.ui.change({ type: "Choice", label: "Size" }, 0);
    await game.frames(2);
    assert.equal(windowProps(game).width, 920);
    const kept = stored(game);
    assert.equal(kept.tab, 0);
    assert.equal(kept.width, 920);
    assert.equal(kept.height, 720);
    assert.equal(kept.sort, "heapBytes");
  },

  "the player drags and resizes it: it keeps the place and the size, and opens there again": async (game, assert) => {
    await open(game);
    const props = windowProps(game);
    assert.equal(props.resizable, true);
    assert.equal(props.onMove, true);
    assert.equal(props.x, undefined, "the game's place until the player moves it");
    game.ui.move("inspector", { x: 300, y: 2000 });   // (kept on the screen: the game's)
    game.ui.resize("inspector", { width: 1000, height: 600 });
    await game.frames(2);
    assert.equal(windowProps(game).x, 300);
    assert.equal(windowProps(game).y, 1080 - 54 - 880, "its bottom on the screen: 880 high when it was dropped");
    assert.equal(windowProps(game).width, 1000);
    assert.equal(windowProps(game).height, 600);
    assert.ok(game.ui.query({ type: "Choice", label: "Size" })?.props.options instanceof Array
      && (game.ui.find({ type: "Choice", label: "Size" }).props.options as string[]).includes("Custom"), "a size of its own");
    const kept = stored(game);
    assert.deepEqual([kept.x, kept.y, kept.width, kept.height], [300, 146, 1000, 600]);
    await pressKey(game);
    await pressKey(game);
    assert.deepEqual([windowProps(game).x, windowProps(game).y, windowProps(game).width], [300, 146, 1000],
      "opened again where it was");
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
} satisfies Tests;
