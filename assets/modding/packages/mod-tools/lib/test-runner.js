// longshot-mod test: runs a mod's tests against the fake game.
//
// It runs on either host (lib/host.js): the game's own `longshot mod test` (QuickJS-ng, the engine the game runs a mod
// on: the mod in a realm of the game's runtime, lib/vm.js) or Node (`longshot-mod test` with no game, a checkout).
//
// A test file is test/*.test.ts or test/*.test.js (or .mts/.mjs, or under tests/), an ES module run by the host, not
// by the game. Nothing is built first: the fake game runs the mod's src/ as the game does, each TypeScript module
// compiled as it is loaded with the game's compiler and options (lib/compile.js: the game's own oxc under the game,
// oxc-transform in Node), and the TypeScript tests, with the mod's sources they import, are compiled the same way (the
// game's module loader; Node's hooks, lib/ts-hooks.js). Types are not checked here: `longshot-mod check`.
// Its default export maps each test's name to a function that gets a fresh FakeGame for the mod (not started yet) and
// the assertions (lib/assert.js: node:assert/strict's, the same on both hosts):
//
//     export default {
//       "logs the hearts": async (game, assert) => {
//         game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
//         await game.frames(1);
//         assert.equal(game.logs[0].text, "hearts: 3 / 3");
//       },
//     };

import assert from "./assert.js";
import fs from "node:fs";
import path from "node:path";
import { register } from "node:module";
import host from "./host.js";
import { contextMark, disposeContexts } from "./vm.js";
import { pathToFileURL } from "node:url";
import { isTypeScript, isTypeScriptMod, loadCompiler, NoCompilerError, toolLine } from "./compile.js";
import { FakeGame, readManifest, schema } from "./fake-game.js";
import { fakeEntry } from "./game-test.js";   // (the setup API on the fake game, and a test entry's options: both places')

let hooked = false;   // lib/ts-hooks.js registered

function tsHooks() {
  // (under the game its module loader compiles a TypeScript test, and the sources it imports, itself)
  if (!hooked && !host.inGame) {
    register(new URL("./ts-hooks.js", import.meta.url));
    hooked = true;
  }
}

const isTsFile = (f) => /\.([mc]?ts|tsx)$/.test(f);

function findTests(modDir) {
  const out = [];
  const walk = (dir) => {
    for (const ent of fs.readdirSync(dir, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))) {
      const p = path.join(dir, ent.name);
      if (ent.isDirectory() && ent.name !== "node_modules" && !ent.name.startsWith("."))
        walk(p);
      else if (ent.isFile() && /\.test\.m?[jt]s$/.test(ent.name))
        out.push(p);
    }
  };
  for (const name of ["test", "tests"])
    if (fs.existsSync(path.join(modDir, name)))
      walk(path.join(modDir, name));
  return out;
}

/**
 * @param {{modDir?: string, filter?: string, echo?: boolean, print?: (line: string) => void}} options
 * @returns {Promise<number>} the exit code: 0 when every test passed, 77 when the mod is TypeScript and there is no
 *   compiler (NoCompilerError says what to install)
 */
export async function runTests({ modDir = ".", filter, echo = false, print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const { manifest, warnings } = readManifest(modDir);
  print(`${manifest.id}: tests against the fake game, API ${schema.version}`);
  for (const w of warnings)
    print(`warning: ${w}`);
  const files = findTests(modDir);
  if (!files.length) {
    print(`no tests: put *.test.ts (or *.test.js) files in ${path.join(modDir, "test")}`);
    return 1;
  }
  const tsTests = files.filter(isTsFile);
  if (isTypeScriptMod(modDir) || tsTests.length || isTypeScript(manifest.entry ?? "")) {
    let compiler;
    try {
      compiler = await loadCompiler(modDir);
    } catch (err) {
      if (!(err instanceof NoCompilerError))
        throw err;
      print(`skipped: ${err.message}`);
      return err.exitCode;
    }
    print(toolLine(compiler));
    for (const w of compiler.warnings)
      print(`warning: ${w}`);
    tsHooks();   // (a TypeScript test, or a JavaScript one that imports the mod's TypeScript sources)
  }
  let passed = 0;
  let failed = 0;
  let skipped = 0;
  for (const file of files) {
    const rel = path.relative(modDir, file);
    let tests;
    try {
      tests = (await import(pathToFileURL(file).href)).default;
      if (!tests || typeof tests !== "object")
        throw new Error("its default export must be an object of { \"test name\": async (game, assert) => {...} }");
    } catch (err) {
      failed++;
      print(`not ok - ${rel}: ${err.stack ?? err}`);
      continue;
    }
    for (const [name, entry] of Object.entries(tests)) {
      if (filter && !name.includes(filter))
        continue;
      // (a function, or { run, fake, game, timeout, skip }: lib/game-test.js, as the game's runner reads it)
      const t = fakeEntry(entry);
      if (t.skip) {
        skipped++;
        print(`ok - ${rel}: ${name} # skip ${t.skip}`);
        continue;
      }
      const mark = contextMark();   // (the realms this test makes are disposed at its end)
      const game = new FakeGame({ modDir, manifest, echo });
      try {
        if (t.error)
          throw new Error(t.error);
        await t.run(game, assert);
        passed++;
        print(`ok - ${rel}: ${name}`);
      } catch (err) {
        if (err && err.name === "SkipTest") {   // (game.skip(reason): the test said it cannot run here)
          skipped++;
          print(`ok - ${rel}: ${name} # skip ${err.message}`);
          continue;
        }
        failed++;
        print(`not ok - ${rel}: ${name}`);
        print(String(err.stack ?? err).split("\n").map((l) => "    " + l).join("\n"));
      } finally {
        try {
          game.stop();
        } finally {
          disposeContexts(mark);   // (its mods' and workers' realms: a run's memory does not grow with its tests)
        }
      }
    }
  }
  print(`${passed} passed, ${failed} failed${skipped ? `, ${skipped} skipped` : ""}`);
  return failed ? 1 : 0;
}
