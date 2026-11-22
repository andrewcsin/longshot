// The mod inspector's window (assets/modding/system/mod-inspector) in the fake game at each body size a fullscreen window has, on
// each of its tabs, each as one batch of the channel's ops (game.ui.batch): what tests/test_modui_layout.py lays out with
// the game's own host (host/modapi/ui.c) and layout (gpu/vk/modui_layout.cpp). Run by that test:
//
//     node tests/modui_inspector_tree.mjs ROOT
//
// prints, for each body and tab, a line `W H PAGE` and a line of the batch's JSON. The mods it shows are made to be hard
// to lay out: a long name, a stopped mod's badge, a native mod, a slow frame, long log lines, faults.
import path from "node:path";
import { pathToFileURL } from "node:url";

const root = path.resolve(process.argv[2] ?? ".");
const { FakeGame, readManifest } = await import(pathToFileURL(path.join(root, "assets/modding/packages/mod-tools/lib/index.js")).href);
const modDir = path.join(root, "assets/modding/system/mod-inspector");
const { manifest } = readManifest(modDir);

// (the bodies: 16:9 at 720, 1080 and 1440 lines (one virtual size); the largest menu size's taller status bar; 21:9 at 1080
// lines; 3440x1440; a 16:10 screen, taller than 1080 virtual px)
const BODIES = [[1920, 940], [1920, 896], [2560, 940], [2580, 940], [1920, 1062]];
const ramp = (n, f) => Array.from({ length: n }, (_v, i) => f(i));

for (const [width, height] of BODIES) {
  const game = new FakeGame({ modDir, manifest });
  const mods = [
    ["mooki/a-mod-with-a-really-quite-remarkably-long-name-for-a-table", { frameMs: 12.5, averageMs: 10.25, maxMs: 120.5,
      faults: 2, warnings: 1234, heapBytes: 63 << 20, history: ramp(120, (i) => (i % 9) * 1.5), budgetUsed: 1.2,
      lastSlow: { frame: 40, faulted: true, cpuMs: 9.1, wallMs: 14.8, apiMs: 9.8, apiCalls: 12,
        calls: [{ name: "actors.list.with.a.long.name.indeed", ms: 7.5, count: 3 }, { name: "game.flags.get", ms: 1.5, count: 8 }],
        gcMs: 1, gcRuns: 2, ownMs: 4, pageFaults: 3 },
      lastFault: "the frame: its script ran 120.5 ms in one frame, past the 8 ms a mod's frame may take",
      logs: ramp(60, (i) => ({ frame: 100 + i, level: ["debug", "info", "warn", "error"][i % 4],
        text: `line ${i}: a log line long enough to need more than one line of the pane it is shown in, as some do` })) }],
    ["mooki/native-hud", { frameMs: 0.5, averageMs: 0.4, history: ramp(120, () => 0.5),
      native: { frameMs: 0.4, averageMs: 0.375, maxMs: 1.2, sitesMs: 0.1, siteCalls: 312, totalMs: 40 } }],
    ["mooki/stopped-by-its-faults", {}],
    ["mooki/heart-hud", { frameMs: 1, averageMs: 1, history: ramp(120, () => 1) }],
  ];
  const made = mods.map(([id, stats]) => {
    game.modStats(id, stats);
    return game.fakeMod(id, {});
  });
  await game.frames(1);
  made[2].stop();   // ("stopped by faults": the widest state's badge, and Restart)
  game.input.holdKey("F8");
  await game.frames(1);
  game.input.releaseKey("F8");
  await game.frames(1);
  game.ui.press({ type: "List", props: { focusKey: "mods" } }, 1);   // (the long-named mod beside the table)
  await game.frames(2);
  game.ui.layout({ type: "Window" }, { width, height });
  await game.frames(1);
  for (let page = 0; page < 3; page++) {
    game.ui.change(game.ui.find({ type: "Tabs" }), page);
    await game.frames(2);
    process.stdout.write(`${width} ${height} ${page}\n${game.ui.batch("inspector")}\n`);
  }
  if (game.ui.refused.length)
    throw new Error("the fake game refused a batch: " + game.ui.refused.join("; "));
  game.stop();
}
