// Source maps in the fake game (lib/source-maps.js, the twin of host/modapi/sourcemap.c): a fault's stack and a warning's
// frames name the mod's original file first. node --test modapi/packages/mod-tools/test/source-maps.test.mjs

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/fake-game.js";
import { build } from "../lib/build.js";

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

function makeMod(files) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-srcmap-"));
  const m = { id: "mooki/srcmap", name: "Source maps", version: "1.0.0", api: "0.1", runtime: "js", entry: "dist/main.js",
    permissions: [] };
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m));
  for (const [name, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), text);
  }
  return dir;
}

test("a fault's stack and a warning's frames name the source, then the built file", async () => {
  const dir = makeMod({ "dist/main.js": MAIN, "dist/main.js.map": JSON.stringify(MAP) });
  const game = new FakeGame({ modDir: dir, strict: false });
  await game.frames(1);
  assert.equal(game.faults.length, 1);
  assert.match(game.faults[0].stack, /at boom \(src\/main\.ts:10:3 \(dist\/main\.js:4:\d+\)\)/);
  const warn = game.logs.find((l) => l.level === "warn");
  assert.ok(warn, JSON.stringify(game.logs));
  assert.match(warn.text, /src\/main\.ts:10:3 \(dist\/main\.js:4:\d+\)/);
  assert.match(warn.text, /src\/main\.ts:20:1 \(dist\/main\.js:6:\d+\)/);
  game.stop();
});

test("a sourceMappingURL comment's map, and a data: URL's", async () => {
  for (const [main, files] of [
    [MAIN + "//# sourceMappingURL=../maps/main.map\n", { "maps/main.map": JSON.stringify({ ...MAP, sources: ["main.ts"], sourceRoot: "../src" }) }],
    [MAIN + "//# sourceMappingURL=data:application/json;base64," + Buffer.from(JSON.stringify(MAP)).toString("base64") + "\n", {}],
  ]) {
    const game = new FakeGame({ modDir: makeMod({ "dist/main.js": main, ...files }), strict: false });
    await game.frames(1);
    assert.match(game.faults[0].stack, /src\/main\.ts:10:3 \(dist\/main\.js:4:\d+\)/);
    game.stop();
  }
});

test("a bad map is said once and the frames stay as they were; no map says nothing", async () => {
  let game = new FakeGame({ modDir: makeMod({ "dist/main.js": MAIN, "dist/main.js.map": '{"version": 3,' }), strict: false });
  await game.frames(2);
  assert.equal(game.faults.length, 2);
  assert.doesNotMatch(game.faults[0].stack, /src\/main\.ts/);
  assert.equal(game.logs.filter((l) => l.text.includes("source map of dist/main.js is left out")).length, 1);
  game.stop();
  game = new FakeGame({ modDir: makeMod({ "dist/main.js": MAIN }), strict: false });
  await game.frames(1);
  assert.ok(!game.logs.some((l) => l.text.includes("source map")));
  game.stop();
});

test("longshot-mod build --source-maps writes a map beside each built file, its source relative to it", async (t) => {
  const src = "const n: number = 1;\nexport function m(): number {\n  return n + 1;\n}\n";
  for (const [tsconfig, sourceMaps] of [[{ compilerOptions: { target: "ES2023" } }, true],
    [{ compilerOptions: { target: "ES2023", sourceMap: true } }, undefined],   // (tsconfig's sourceMap asks for them)
    [{ compilerOptions: { target: "ES2023" } }, undefined]]) {                // (neither: none, as before)
    const dir = makeMod({ "src/main.ts": src, "tsconfig.json": JSON.stringify(tsconfig) });
    try {
      assert.equal(await build({ modDir: dir, sourceMaps, print: () => {} }), 0);
    } catch (err) {
      if (err && err.name === "NoCompilerError")
        return t.skip("no TypeScript compiler here (the mod's typescript, or Node 22.13's type stripping)");
      throw err;
    }
    const js = fs.readFileSync(path.join(dir, "dist", "main.js"), "utf8");
    const mapFile = path.join(dir, "dist", "main.js.map");
    if (tsconfig.compilerOptions.sourceMap || sourceMaps) {
      const map = JSON.parse(fs.readFileSync(mapFile, "utf8"));
      assert.match(js, /\/\/# sourceMappingURL=main\.js\.map\n$/);
      assert.deepEqual(map.sources, ["../src/main.ts"]);
      // the built line of "return" (the header's line before the compiler's) maps to the source's line 3
      const { SourceMap } = await import("node:module");
      const lines = js.split("\n");
      const at = lines.findIndex((l) => l.includes("return"));
      const e = new SourceMap(map).findEntry(at, lines[at].indexOf("return"));
      assert.equal(e.originalLine, 2, JSON.stringify(e));
    } else {
      assert.ok(!fs.existsSync(mapFile));
      assert.doesNotMatch(js, /sourceMappingURL/);
    }
  }
});
