// The mod inspector's tests, run with `longshot-mod test` against the fake game (tests/test_modapi_schema.py runs them with
// the example mods). The fake game times nothing: a test sets the numbers inspect() gives (game.modStats, a stand-in's
// log lines too), and reads what the mod's mods.control calls asked (game.controls). It trusts this mod as a system mod
// by its folder, assets/modding/system/. TypeScript, compiled on the fly by `longshot-mod test`, as src/ is.

import type { DrawCommand, FakeGame, Tests, UiNode } from "@longshot/mod-tools";

/** The player presses the inspector's key (F8) once: the window opens at that frame's end (or, while the game has the
 *  input, closes) */
async function pressKey(game: FakeGame): Promise<void> {
  await game.frames(1);
  game.input.holdKey("F8");
  await game.frames(1);
  game.input.releaseKey("F8");
  await game.frames(1);
}

/** Opens the window: it takes the input as it opens */
const open = pressKey;

/** The player closes it (Esc, B, its close box): the mod unmounts it at its next frame */
async function close(game: FakeGame): Promise<void> {
  game.ui.close("inspector");
  await game.frames(2);
}

const TABLE = { type: "List", props: { focusKey: "mods" } };
const windowText = (game: FakeGame): string => game.ui.text(game.ui.window("inspector")?.root);
const listText = (game: FakeGame): string => game.ui.text(game.ui.find(TABLE));
const windowProps = (game: FakeGame): Readonly<Record<string, unknown>> => game.ui.window("inspector")?.root.props ?? {};
const stored = (game: FakeGame): Record<string, unknown> =>
  ((game.storedData("global") ?? {}) as Record<string, Record<string, unknown>>).view ?? {};
const texts = (draw: DrawCommand[]): string[] => draw.flatMap((c) => (c.op === "text" ? [c.text] : []));
/** Shows a tab: 0 Mods, 1 Log, 2 Frame */
async function tab(game: FakeGame, i: number): Promise<void> {
  game.ui.change(game.ui.find({ type: "Tabs" }), i);
  await game.frames(1);
}
/** Chooses the table's row i (0: the inspector itself, the system mods first): the mod shown beside it */
async function choose(game: FakeGame, i: number): Promise<void> {
  game.ui.press(TABLE, i);
  await game.frames(2);
}

const ramp = (n: number, f: (i: number) => number): number[] => Array.from({ length: n }, (_v, i) => f(i));
const SLOW = { frame: 40, faulted: true, cpuMs: 9.1, wallMs: 14.8, apiMs: 9.8, apiCalls: 12,
  calls: [{ name: "actors.list", ms: 7.5, count: 3 }, { name: "game.flags.get", ms: 1.5, count: 8 }], gcMs: 1, gcRuns: 2,
  ownMs: 4, pageFaults: 3 };
// (the frame graph's width on a 16:9 screen: the body's 1920 less the window's padding (2 x 16), the table's least (its
// columns 748, the Mod column's 220, 7 gaps of 8, the scroll bar's room 14 and its padding 2 x 12: 1062), the gap between
// the panes (16), the mod pane's padding (2 x 12) and its scroll bar's room (14); and on a 2560-wide one, the table half
// the width)
const TABLE_MIN = 748 + 220 + 56 + 14 + 24;
const GRAPH_W = 1920 - 32 - TABLE_MIN - 16 - 24 - 14, WIDE_GRAPH_W = 2560 - 32 - Math.round(2528 * 0.5) - 16 - 24 - 14;
// (the bodies a fullscreen window has: 16:9 at 720, 1080 and 1440 lines is 1920 x 940 of virtual px at the default menu size;
// the largest menu size's taller status bar; 21:9 at 1080 and 1440 lines; a 16:10 screen, taller)
const BODIES = [{ width: 1920, height: 940 }, { width: 1920, height: 896 }, { width: 2560, height: 940 },
  { width: 2580, height: 940 }, { width: 1920, height: 1062 }];
/** The sort arrow a column's title shows ("arrow-down": the most first), or null */
const arrowOf = (game: FakeGame, title: string): string | null => {
  const b = game.ui.find({ type: "Button", text: title });
  const icon = b.children.find((c) => c.type === "Icon");
  return icon ? String(icon.props.name) : null;
};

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
    assert.equal(stored(game).page, undefined);
  },

  "its key opens it fullscreen with the input: the cards, a row a mod and the totals, the mod beside; Esc closes it":
  async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1.5, averageMs: 1.25, maxMs: 9, history: [0.5, 1, 1.5], heapBytes: 300 << 10,
      faults: 1, warnings: 4 });
    await open(game);
    assert.deepEqual(game.ui.windows().map((w) => w.id), ["inspector"]);
    assert.equal(windowProps(game).fullscreen, true);
    assert.equal(windowProps(game).width, undefined, "no size of its own: the screen's");
    assert.equal(game.ui.focused(), "inspector", "the game gets no input while it is open");
    const text = windowText(game);
    for (const s of ["Mod inspector", "Live: 4 reads a second", "Pause", "Scripts this frame", "1.50 ms", "Over a second",
      "1.25 ms", "a mod's most 9.00 ms", "Mods running", "2 of 2", "Faults", "4 frames over 2 ms", "Heap", "300 KB"])
      assert.ok(text.includes(s), `${s} in: ${text}`);
    for (const t of ["Mods", "Log", "Frame"])
      assert.equal(game.ui.findAll({ type: "Tab", title: t }).length, 1, `the ${t} tab`);
    const rows = listText(game);
    assert.ok(rows.includes("mooki/heart-hud") && rows.includes("running"), rows);
    assert.ok(rows.includes("1.50 ms") && rows.includes("1.25 ms") && rows.includes("9.00 ms"), rows);
    assert.ok(rows.includes("1 / 4") && rows.includes("300 KB"), rows);
    assert.ok(text.includes("All 2 mods"), text);
    assert.ok(text.includes("Its last frames") && text.includes("mooki/heart-hud"), "the first mod not itself, beside: " + text);
    assert.equal(game.ui.findAll({ type: "Canvas" }).length, 1, "only the tab shown has its content: the mod's graph");
    await close(game);
    assert.equal(game.ui.windows().length, 0);
    assert.equal(game.ui.focused(), null);
    await pressKey(game);
    assert.equal(game.ui.focused(), "inspector", "opened again, with the input again");
  },

  "its key toggles it: F8 with the window open closes it, and the press that closed it opens nothing": async (game, assert) => {
    await open(game);
    assert.equal(game.ui.focused(), "inspector");
    game.input.holdKey("F8");
    await game.frames(3);
    assert.equal(game.ui.windows().length, 0, "closed by its key, as by Esc");
    assert.equal(game.ui.focused(), null, "the game has the input back");
    game.input.releaseKey("F8");
    await game.frames(2);
    assert.equal(game.ui.windows().length, 0, "the key held through the close did not open it again");
    await pressKey(game);
    assert.equal(game.ui.focused(), "inspector", "pressed again: open");
  },

  "Back (Esc, B, a right click) closes it, once: it unmounts, and the game has the input": async (game, assert) => {
    await open(game);
    assert.equal(game.ui.back(), "inspector", "Back closed the window with the input");
    await game.frames(2);
    assert.equal(game.ui.windows().length, 0);
    assert.equal(game.ui.mounts().filter((m) => m.surface === "window").length, 0, "its onClose unmounted it");
    assert.equal(game.ui.back(), null, "Back with no window open is the game's (or the menu's), not a mod's");
  },

  "a fullscreen window: never dragged nor resized; its graphs take the room of a wider screen": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { history: ramp(120, () => 1) });
    await open(game);
    assert.throws(() => game.ui.move("inspector", { x: 300, y: 200 }), /fullscreen/);
    assert.throws(() => game.ui.resize("inspector", { width: 1000, height: 600 }), /fullscreen/);
    assert.equal(game.ui.find({ type: "Canvas" }).props.width, GRAPH_W);
    game.ui.layout({ type: "Window" });   // (the screen's: 1920 x 940, between the title bar and the status bar)
    await game.frames(1);
    assert.equal(game.ui.find({ type: "Canvas" }).props.width, GRAPH_W);
    game.ui.layout({ type: "Window" }, { width: 2560, height: 940 });   // (an ultrawide's body)
    await game.frames(1);
    assert.equal(game.ui.find({ type: "Canvas" }).props.width, WIDE_GRAPH_W);
    await tab(game, 2);
    assert.equal(game.ui.find({ type: "Canvas" }).props.width, 2560 - 32 - 420 - 16, "the stacked graph beside its legend");
  },

  "every body size, from 1280x720 to an ultrawide: what it lays out fits the body, each tab": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { history: ramp(120, () => 1), lastSlow: SLOW, native: { frameMs: 0.4, averageMs: 0.4,
      maxMs: 1, sitesMs: 0.1, siteCalls: 3, totalMs: 4 } });
    await open(game);
    await choose(game, 1);
    for (const body of BODIES) {
      game.ui.layout({ type: "Window" }, body);
      await game.frames(1);
      for (let page = 0; page < 3; page++) {
        await tab(game, page);
        const root = game.ui.window("inspector")?.root.children[0];
        if (!root)
          throw new Error("no window's column");
        const h = Number(root.props.height), w = body.width - 32;
        assert.ok(h + 32 <= body.height, `${body.width}x${body.height}: the column (${h}) inside the body`);
        const [header, tabs] = root.children;
        assert.equal(Number(header?.props.height) + 12 + Number(tabs?.props.height), h, "the header, the gap, the tabs");
        // (each node with a width of its own no wider than the content, each with a height no taller than a tab's page)
        const walk = (n: UiNode): void => {
          if (n.props.width !== undefined)
            assert.ok(Number(n.props.width) <= w, `${body.width}x${body.height}: ${n.type} ${n.props.width} wide, past ${w}`);
          if (n !== root && n !== tabs && n.props.height !== undefined)
            assert.ok(Number(n.props.height) <= Number(tabs?.props.height) - 62,
              `${body.width}x${body.height}: ${n.type} ${n.props.height} high`);
          n.children.forEach(walk);
        };
        walk(tabs!);
        const canvas = game.ui.query({ type: "Canvas" });
        if (canvas && page === 0)
          assert.ok(Number(canvas.props.width) >= 600, "the mod's graph keeps its room");
        // (the game's own host takes the tree as it is: tests/test_modui_layout.py lays it out with the game's layout)
        assert.ok(JSON.parse(game.ui.batch("inspector")).length > 100);
      }
    }
    assert.equal(game.ui.refused.length, 0, game.ui.refused.join("; "));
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
    assert.equal(arrowOf(game, "1 s"), null);
    game.ui.press("1 s");
    await game.frames(1);
    assert.deepEqual(order(), ["mooki/bbb", "mooki/aaa", "Mod inspector"]);
    assert.equal(arrowOf(game, "1 s"), "arrow-down", "the most first");
    game.ui.press("1 s");
    await game.frames(1);
    assert.deepEqual(order(), ["Mod inspector", "mooki/aaa", "mooki/bbb"]);
    assert.equal(arrowOf(game, "1 s"), "arrow-up", "the least first");
    game.ui.press("1 s");
    await game.frames(1);
    assert.equal(arrowOf(game, "1 s"), null, "the load order again");
    game.ui.press("Mod");
    await game.frames(1);
    assert.equal(arrowOf(game, "Mod"), "arrow-up", "names from A");
    game.ui.press("Mod");
    await game.frames(1);
    assert.deepEqual(order(), ["mooki/bbb", "mooki/aaa", "Mod inspector"]);
    assert.equal(arrowOf(game, "Mod"), "arrow-down");
  },

  "choosing a row shows it beside the table: its numbers, its claims, its UI": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 3, averageMs: 2.5, maxMs: 6, history: [1, 3, 9], warnings: 4,
      claims: ["camera"], ui: { nodes: 12, ops: 40 }, heapBytes: 2 << 20, gcMs: 0.5, gcRuns: 7, subscriptions: 5 });
    await open(game);
    await choose(game, 0);
    assert.ok(windowText(game).includes("system/mod-inspector (built in)"), windowText(game));
    await choose(game, 1);
    assert.equal(game.ui.find(TABLE).props.selected, 1);
    const text = windowText(game);
    for (const s of ["mooki/heart-hud", "3.00 ms", "2.50 ms", "6.00 ms", "38% of 8 ms", "2.0 MB", "of 64.0 MB", "0.50 ms", "7 runs",
      "12 nodes", "40 ops", "camera", "Slow frames", "over 2 ms", "the slowest of the last 3: 9.00 ms, the newest"])
      assert.ok(text.includes(s), `${s} in: ${text}`);
  },

  "mods by their names; the id only beside a name two mods share, and under the name in the mod's pane": async (game, assert) => {
    game.fakeMod("mooki/enemy-names", { name: "Enemy Names" });
    game.fakeMod("mooki/aaa", { name: "Twins" });
    game.fakeMod("mooki/bbb", { name: "Twins" });
    game.modStats("mooki/bbb", { logs: [{ frame: 7, level: "warn", text: "b1" }] });
    await open(game);
    const t = listText(game);
    for (const s of ["Enemy Names", "Twins (mooki/aaa)", "Twins (mooki/bbb)"])
      assert.ok(t.includes(s), `${s} in: ${t}`);
    assert.ok(!t.includes("mooki/enemy-names"), t);
    await choose(game, 1);
    assert.ok(game.ui.query({ type: "Text", text: /^Enemy Names / }) && windowText(game).includes("mooki/enemy-names"),
      windowText(game));
    await tab(game, 1);
    assert.ok(game.ui.query("7  [Twins (mooki/bbb)]  warn: b1"), game.ui.text(game.ui.find({ type: "List" })));
    const options = game.ui.find({ type: "Choice", label: "Mod" }).props.options as string[];
    assert.deepEqual(options.slice(2), ["Enemy Names", "Twins (mooki/aaa)", "Twins (mooki/bbb)"]);
  },

  "moving the table's selection (the arrows, the D-pad) shows that mod, and it is kept": async (game, assert) => {
    game.fakeMod("mooki/aaa", {});
    game.fakeMod("mooki/bbb", {});
    await open(game);
    game.ui.change(TABLE, 2);
    await game.frames(2);
    assert.ok(game.ui.query({ type: "Text", text: /^mooki\/bbb / }), windowText(game));
    assert.equal(stored(game).mod, "mooki/bbb");
  },

  "the graph: a bar a frame, the budget lines, the frame marked; within its commands' cap": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { frameMs: 1, history: ramp(120, (i) => (i === 100 ? 12 : 0.5 + (i % 7) * 0.5)) });
    await open(game);
    await choose(game, 1);
    let draw = game.ui.canvas();
    const rects = draw.filter((c) => c.op === "rect"), lines = draw.filter((c) => c.op === "line");
    assert.equal(rects.length, 121, "the plot and 120 bars");
    assert.ok(draw.length <= 120 + 18, `${draw.length} commands`);
    assert.equal(rects.filter((r) => r.fill === "danger").length, 1, "the 12 ms frame, past a callback's budget");
    for (const label of ["warning 2 ms", "callback 5 ms", "fault 8 ms"])
      assert.ok(draw.some((c) => c.op === "text" && c.text === label), label);
    assert.equal(lines.length, 5, "the middle, three budget lines and the cursor");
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
    // (the middle of that frame's bar: the plot between the scale's 64 px at its left and 10 at its right)
    const xOf = (ago: number): number => 64 + (119 - ago + 0.5) * ((w - 64 - 10) / 120);
    game.ui.pointer(canvas, { x: xOf(19), y: 100 });
    await game.frames(1);
    assert.ok(texts(game.ui.canvas()).includes("19 frames ago: 12.0 ms"), texts(game.ui.canvas()).join(" | "));
    assert.equal(game.ui.canvas().filter((c) => c.op === "line").length, 6, "the middle, the budget lines, the mark, the hover");
    game.ui.pointer(canvas, { x: xOf(5), y: 100, kind: "down" });
    await game.frames(1);
    assert.ok(windowText(game).includes("5 frames ago: 1.00 ms"), "a click marks the frame: " + windowText(game));
    game.ui.pointer(canvas, { x: 0, y: 0, kind: "leave" });
    await game.frames(1);
    assert.ok(!texts(game.ui.canvas()).some((t) => t.includes("frames ago")), texts(game.ui.canvas()).join(" | "));
  },

  "where the time of its last slow frame went, as bars: inspect()'s lastSlow": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.modStats("mooki/heart-hud", { lastSlow: SLOW, lastFault: "the frame: its script ran 9.1 ms in one frame" });
    await open(game);
    await choose(game, 1);
    const text = windowText(game);
    assert.ok(game.ui.query("Its last slow frame (frame 40, a fault for time)"), String(game.ui));
    for (const s of ["9.10 ms of CPU, 14.8 ms on the wall clock; 3 major page faults", "actors.list (3 calls)", "7.50 ms",
      "game.flags.get (8 calls)", "1.50 ms", "the API's other calls (1)", "0.80 ms", "the garbage collector (2 runs)", "1.00 ms",
      "its own JavaScript", "4.00 ms", "Last fault: the frame: its script ran 9.1 ms in one frame"])
      assert.ok(text.includes(s), `${s} in: ${text}`);
    assert.equal(game.ui.findAll({ type: "Progress" }).length, 5 + 2 + 3,
      "a bar a part; the budget's and heap's tiles; the table's two rows and its totals");
  },

  "a slow frame only warned about, without page faults counted, and none before one": async (game, assert) => {
    game.fakeMod("mooki/aaa", {});
    game.fakeMod("mooki/bbb", {});
    game.modStats("mooki/aaa", { lastSlow: { cpuMs: 3, calls: [], pageFaults: null } });
    await open(game);
    await choose(game, 1);
    const text = windowText(game);
    assert.ok(game.ui.query(/^Its last slow frame .*over the warning\)$/), String(game.ui));
    assert.ok(text.includes("major page faults not counted here")
      && text.includes("the garbage collector (0 runs)") && text.includes("its own JavaScript"), text);
    await choose(game, 2);
    assert.equal(game.ui.query(/^Its last slow frame/), null, String(game.ui));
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
    await choose(game, 1);
    game.ui.press("Turn off");
    await game.frames(1);
    assert.deepEqual(game.controls, [{ op: "setEnabled", id: "mooki/heart-hud", on: false }]);
    assert.equal(game.ui.query("Reload"), null, "no Reload for a stand-in, which is no folder mod");
  },

  "Restart for a mod stopped by its faults, and the card counts it": async (game, assert) => {
    const mod = game.fakeMod("mooki/heart-hud", {});
    await game.frames(1);
    mod.stop();
    await open(game);
    await choose(game, 1);
    assert.ok(windowText(game).includes("stopped by faults") && windowText(game).includes("1 stopped or failed"),
      windowText(game));
    game.ui.press("Restart");
    await game.frames(1);
    assert.deepEqual(game.controls, [{ op: "restart", id: "mooki/heart-hud" }]);
  },

  "the Log tab: every mod's lines by frame, filtered by mod and level": async (game, assert) => {
    game.fakeMod("mooki/aaa", {});
    game.fakeMod("mooki/bbb", {});
    game.modStats("mooki/aaa", { logs: [{ frame: 5, level: "info", text: "a1" }, { frame: 9, level: "warn", text: "a2" }] });
    game.modStats("mooki/bbb", { logs: [{ frame: 7, level: "error", text: "b1" }] });
    await open(game);
    await tab(game, 1);
    const logText = (): string => game.ui.text(game.ui.find({ type: "List" }));
    const t = logText();
    assert.ok(t.indexOf("a1") < t.indexOf("b1") && t.indexOf("b1") < t.indexOf("a2"), t);
    assert.ok(game.ui.query("7  [mooki/bbb]  error: b1"), t);
    assert.equal(game.ui.find({ type: "List" }).props.follow, "end", "the newest line kept in view as lines come");
    game.ui.change({ type: "Choice", label: "Mod" }, 3);   // (All mods, the inspector, aaa, bbb)
    await game.frames(1);
    assert.ok(game.ui.query("7  error: b1") && !logText().includes("a1"), logText());
    game.ui.change({ type: "Choice", label: "Mod" }, 0);
    game.ui.change({ type: "Choice", label: "Show" }, 2);
    await game.frames(1);
    assert.ok(!logText().includes("a1") && logText().includes("a2"), logText());
  },

  "the Frame tab stacks the mods' frames, with each one's share of the marked frame": async (game, assert) => {
    for (let i = 0; i < 9; i++) {
      game.fakeMod(`mooki/m${i}`, {});
      game.modStats(`mooki/m${i}`, { frameMs: 0.1 * (i + 1), averageMs: 0.1 * (i + 1), history: ramp(120, () => 0.1 * (i + 1)) });
    }
    await open(game);
    await tab(game, 2);
    const draw = game.ui.canvas();
    assert.equal(draw.filter((c) => c.op === "rect").length - 1, 7 * 120,
      "six mods by name and the others together, a bar each a frame");
    assert.ok(draw.length <= 7 * 120 + 16, `${draw.length} commands`);
    const text = windowText(game);
    assert.ok(text.includes("mooki/m8") && text.includes("3 other mods"), text);
    assert.ok(text.includes("The newest frame 4.50 ms the mods' scripts together"), text);
    assert.ok(draw.some((c) => c.op === "text" && c.text === "all mods' warning 4 ms"), "the all-mods warning");
    game.ui.change({ type: "Slider", label: "Frames ago" }, 7);
    await game.frames(1);
    assert.ok(windowText(game).includes("7 frames ago 4.50 ms"), windowText(game));
  },

  "it keeps its tab, sort and mod, and opens with them again; 0.3.0's size and place are not read": async (game, assert) => {
    game.fakeMod("mooki/heart-hud", {});
    game.seedStorage("global", { view: { page: 2, tab: 3, width: 1400, height: 1000, x: 300, y: 40, size: 2, sort: "heapBytes",
      desc: true, future: 1 } });
    await open(game);
    assert.equal(game.ui.find({ type: "Tabs" }).props.selected, 2);
    assert.deepEqual([windowProps(game).x, windowProps(game).width, windowProps(game).fullscreen], [undefined, undefined, true]);
    await tab(game, 0);
    assert.equal(arrowOf(game, "Heap"), "arrow-down", "the sort kept");
    await choose(game, 0);
    const kept = stored(game);
    assert.deepEqual([kept.page, kept.sort, kept.desc, kept.mod], [0, "heapBytes", true, "system/mod-inspector"]);
    assert.ok(!("width" in kept) && !("x" in kept) && !("tab" in kept), JSON.stringify(kept));
    await close(game);
    await open(game);
    assert.ok(windowText(game).includes("system/mod-inspector (built in)"), "the mod kept: " + windowText(game));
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
    assert.ok(listText(game).includes("2.00 ms") && windowText(game).includes("Paused: numbers held"), listText(game));
    game.ui.press("Resume");
    await game.frames(16);
    assert.ok(listText(game).includes("3.00 ms"), listText(game));
  },

  "a native mod's time: its card and its section beside the table, and native in the corner's words": async (game, assert) => {
    game.fakeMod("mooki/native-hud", {});
    game.modStats("mooki/native-hud", { frameMs: 0.5, native: { frameMs: 0.4, averageMs: 0.375, maxMs: 1.2, sitesMs: 0.1,
      siteCalls: 312, totalMs: 40 } });
    game.setSetting("overlay", true);
    await open(game);
    await choose(game, 1);
    const text = windowText(game);
    assert.ok(text.includes("native code: this frame 0.40 ms, over a second 0.38 ms, at most 1.20 ms; sites 0.10 ms (312 calls)"),
      text);
    assert.ok(text.includes("40.0 ms since it started"), text);
    assert.ok(text.includes("Native this frame 0.50 ms"), text);
    assert.equal(game.ui.text(game.ui.hud()[0]), "mods: 0.50 ms, native 0.50 ms, 0 faults");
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
