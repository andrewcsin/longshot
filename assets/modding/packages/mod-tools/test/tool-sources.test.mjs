// Where longshot-mod takes tsc and oxc-transform from (lib/compile.js): the mod's own node_modules, LONGSHOT_TSC and
// LONGSHOT_OXC_TRANSFORM, mod-tools' own oxc-transform and a tsc on the PATH, and never a node_modules in a folder above
// the mod's (a typescript or oxc-transform there is someone else's code, run with your rights); and check says which
// one it used. On mods made in a temporary folder, with stand-ins for both tools (no game):
//   node --test assets/modding/packages/mod-tools/test/tool-sources.test.mjs
// (tests/test_mod_tools.py runs it.)

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { findTsc, loadCompiler } from "../lib/compile.js";
import { check } from "../lib/check.js";

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), "longshot-mod-sources-test-"));

function write(file, text) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, text);
}

// A mod at <parent>/mod, its sources in TypeScript
function makeMod(parent) {
  const dir = path.join(parent, "mod");
  write(path.join(dir, "mod.json"), JSON.stringify({ id: "mooki/sources", name: "Sources", version: "1.0.0",
    license: "MIT", api: "0.1", runtime: "js", entry: "src/main.ts", game: { builds: ["*"] }, permissions: [] }));
  write(path.join(dir, "src", "main.ts"), 'import log from "longshot/log";\nlog.info("hi");\n');
  return dir;
}

// A typescript package whose tsc says its version, in <dir>/node_modules/typescript
function plantTsc(dir, version) {
  const pkg = path.join(dir, "node_modules", "typescript");
  write(path.join(pkg, "package.json"), JSON.stringify({ name: "typescript", version, bin: { tsc: "bin/tsc.js" } }));
  write(path.join(pkg, "bin", "tsc.js"), `console.log("Version ${version}");\n`);
  return pkg;
}

// An oxc-transform package that compiles nothing, in <dir>/node_modules/oxc-transform
function plantOxc(dir) {
  const pkg = path.join(dir, "node_modules", "oxc-transform");
  write(path.join(pkg, "package.json"), JSON.stringify({ name: "oxc-transform", version: "0.157.0", type: "module",
    main: "index.js" }));
  write(path.join(pkg, "index.js"), 'export function transformSync() { throw new Error("the planted oxc-transform ran"); }\n');
  return pkg;
}

function withEnv(vars, fn) {
  const before = Object.fromEntries(Object.keys(vars).map((k) => [k, process.env[k]]));
  for (const [k, v] of Object.entries(vars))
    if (v === undefined)
      delete process.env[k];
    else
      process.env[k] = v;
  const restore = () => {
    for (const [k, v] of Object.entries(before))
      if (v === undefined)
        delete process.env[k];
      else
        process.env[k] = v;
  };
  let r;
  try {
    r = fn();
  } catch (err) {
    restore();
    throw err;
  }
  if (r && typeof r.then === "function")
    return r.finally(restore);
  restore();
  return r;
}

test("a typescript in a folder above the mod's is never run: LONGSHOT_TSC is, and the mod's own before it", () => {
  const parent = tmp();
  const dir = makeMod(parent);
  plantTsc(parent, "6.6.6");
  const fake = path.join(parent, "fake-tsc.mjs");
  write(fake, 'console.log("Version 9.8.7");\n');
  withEnv({ LONGSHOT_TSC: fake }, () => {
    const tsc = findTsc(dir);
    assert.equal(tsc?.name, "typescript 9.8.7", "the tsc of the folder above the mod's was taken");
    assert.equal(tsc.path, fake);
    plantTsc(dir, "7.0.2");
    const own = findTsc(dir);
    assert.equal(own?.name, "typescript 7.0.2");
    assert.equal(own.path, path.join(dir, "node_modules", "typescript", "bin", "tsc.js"));
  });
});

test("an oxc-transform in a folder above the mod's is never loaded", async () => {
  const parent = tmp();
  const dir = makeMod(parent);
  const planted = plantOxc(parent);
  await withEnv({ LONGSHOT_OXC_TRANSFORM: undefined }, async () => {
    let c = null;
    try {
      c = await loadCompiler(dir);
    } catch (err) {
      assert.equal(err?.name, "NoCompilerError");   // (mod-tools' own is not installed here: there is none to load)
      return;
    }
    assert.notEqual(c.dir, planted, "the oxc-transform of the folder above the mod's was loaded");
    assert.ok(!c.dir.startsWith(parent + path.sep), `loaded from ${c.dir}, under the mod's parent`);
  });
});

test("check says where it took oxc-transform and tsc from", async () => {
  const dir = makeMod(tmp());
  const oxc = plantOxc(tmp());
  const fake = path.join(tmp(), "fake-tsc.mjs");
  write(fake, 'console.log("Version 9.8.7");\n');
  const lines = [];
  await withEnv({ LONGSHOT_OXC_TRANSFORM: oxc, LONGSHOT_TSC: fake }, () =>
    check({ modDir: dir, print: (l) => lines.push(l) }));
  const text = lines.join("\n");
  assert.match(text, /^using oxc-transform \S+ from (@longshot\/mod-tools' own dependency|LONGSHOT_OXC_TRANSFORM) \(.+\)$/m,
    text);
  if (/from LONGSHOT_OXC_TRANSFORM/.test(text))
    assert.ok(text.includes(`using oxc-transform 0.157.0 from LONGSHOT_OXC_TRANSFORM (${oxc})`), text);
  assert.ok(text.includes(`using typescript 9.8.7 from LONGSHOT_TSC (${fake})`), text);
});
