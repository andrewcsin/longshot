// Source maps in the fake game (lib/source-maps.js, the twin of host/modapi/sourcemap.c): a fault's stack and a warning's
// frames name the mod's original file first: a TypeScript module's through the compile's map, a JavaScript one's
// through the map it ships. node --test assets/modding/packages/mod-tools/test/source-maps.test.mjs

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/fake-game.js";
import { loadCompiler } from "../lib/compile.js";

const B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
function vlq(v) {
  v = v < 0 ? (-v << 1) | 1 : v << 1;
  let out = "";
  do {
    let d = v & 31;
    v >>>= 5;
    if (v)
      d |= 32;
    out += B64[d];
  } while (v);
  return out;
}
// per generated line, segments [column, source, source line, source column] (0-based)
function mappings(lines) {
  let prev = [0, 0, 0];
  return lines.map((segs) => {
    let col = 0;
    return segs.map(([c, s, l, sc]) => {
      const t = vlq(c - col) + vlq(s - prev[0]) + vlq(l - prev[1]) + vlq(sc - prev[2]);
      col = c, prev = [s, l, sc];
      return t;
    }).join(",");
  }).join(";");
}

const MAIN = 'import game from "longshot/game";\n'
  + 'import log from "longshot/log";\n'
  + "function boom() {\n"
  + '  throw new TypeError("boom");\n'
  + "}\n"
  + "game.frame.on(() => { try { boom(); } catch (e) { log.warn(e); } boom(); });\n";
const MAP = { version: 3, file: "main.js", sources: ["../src/main.ts"], names: [],
  mappings: mappings([[], [], [], [[0, 0, 9, 2]], [], [[0, 0, 19, 0]]]) };

function makeMod(files, entry = "lib/main.js") {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-srcmap-"));
  const m = { id: "mooki/srcmap", name: "Source maps", version: "1.0.0", api: "0.1", runtime: "js", entry,
    permissions: [] };
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m));
  for (const [name, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), text);
  }
  return dir;
}

test("a JavaScript module's map: a fault's stack and a warning's frames name the source, then the module", async () => {
  const dir = makeMod({ "lib/main.js": MAIN, "lib/main.js.map": JSON.stringify(MAP) });
  const game = new FakeGame({ modDir: dir, strict: false });
  await game.frames(1);
  assert.equal(game.faults.length, 1);
  assert.match(game.faults[0].stack, /at boom \(src\/main\.ts:10:3 \(lib\/main\.js:4:\d+\)\)/);
  const warn = game.logs.find((l) => l.level === "warn");
  assert.ok(warn, JSON.stringify(game.logs));
  assert.match(warn.text, /src\/main\.ts:10:3 \(lib\/main\.js:4:\d+\)/);
  assert.match(warn.text, /src\/main\.ts:20:1 \(lib\/main\.js:6:\d+\)/);
  game.stop();
});

test("a sourceMappingURL comment's map, and a data: URL's", async () => {
  for (const [main, files] of [
    [MAIN + "//# sourceMappingURL=../maps/main.map\n", { "maps/main.map": JSON.stringify({ ...MAP, sources: ["main.ts"], sourceRoot: "../src" }) }],
    [MAIN + "//# sourceMappingURL=data:application/json;base64," + Buffer.from(JSON.stringify(MAP)).toString("base64") + "\n", {}],
  ]) {
    const game = new FakeGame({ modDir: makeMod({ "lib/main.js": main, ...files }), strict: false });
    await game.frames(1);
    assert.match(game.faults[0].stack, /src\/main\.ts:10:3 \(lib\/main\.js:4:\d+\)/);
    game.stop();
  }
});

test("a bad map is said once and the frames stay as they were; no map says nothing", async () => {
  let game = new FakeGame({ modDir: makeMod({ "lib/main.js": MAIN, "lib/main.js.map": '{"version": 3,' }), strict: false });
  await game.frames(2);
  assert.equal(game.faults.length, 2);
  assert.doesNotMatch(game.faults[0].stack, /src\/main\.ts/);
  assert.equal(game.logs.filter((l) => l.text.includes("source map of lib/main.js is left out")).length, 1);
  game.stop();
  game = new FakeGame({ modDir: makeMod({ "lib/main.js": MAIN }), strict: false });
  await game.frames(1);
  assert.ok(!game.logs.some((l) => l.text.includes("source map")));
  game.stop();
});

test("a TypeScript module's frames name the source's line and column, through the compile's own map", async (t) => {
  // (four lines of types before the code: the compiled module's lines are not the source's)
  const src = "type A = {\n  x: number;\n};\ninterface B { y: string }\n"
    + 'import game from "longshot/game";\n'
    + "function boom(a: A): never {\n"
    + '  throw new TypeError("boom " + a.x);\n'
    + "}\n"
    + "game.frame.on(() => boom({ x: 1 }));\n";
  const dir = makeMod({ "src/main.ts": src }, "src/main.ts");
  try {
    await loadCompiler(dir);
  } catch (err) {
    if (err?.name === "NoCompilerError")
      return t.skip("no oxc-transform here");
    throw err;
  }
  const game = new FakeGame({ modDir: dir, strict: false });
  await game.frames(1);
  assert.equal(game.faults.length, 1);
  assert.match(game.faults[0].stack, /at boom \(src\/main\.ts:7:9\)/);
  game.stop();
});
