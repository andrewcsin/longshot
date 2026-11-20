// longshot-mod test: runs a mod's tests against the fake game.
//
// A test file is test/*.test.ts or test/*.test.js (or .mts/.mjs, or under tests/), an ES module run by Node, not by
// the game. A TypeScript mod is built first (longshot-mod build, with the mod's tsc: lib/compile.js), and the fake game
// runs its dist/, as the game does; the TypeScript tests, and the mod's sources they import, are compiled by the same
// tsc into a temporary folder and loaded from it (lib/ts-hooks.js). With no tsc, the quick path: the mod and its tests
// are compiled on the fly with Node's type stripping (.ts only, Node 22.13 or later), and the fake game runs src/.
// Its default export maps each test's name to a function that gets a fresh FakeGame for the mod (not started yet) and
// node:assert/strict:
//
//     export default {
//       "logs the hearts": async (game, assert) => {
//         game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
//         await game.frames(1);
//         assert.equal(game.logs[0].text, "hearts: 3 / 3");
//       },
//     };

import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { register } from "node:module";
import { pathToFileURL } from "node:url";
import { MessageChannel } from "node:worker_threads";
import { builtName, compilerFor, isTypeScriptMod, NoCompilerError, runFromSources, tscEmit } from "./compile.js";
import { FakeGame, readManifest, schema } from "./fake-game.js";
import { build } from "./build.js";

let hooks = null;   // the port to lib/ts-hooks.js, once they are registered

function tsHooks() {
  if (!hooks) {
    const { port1, port2 } = new MessageChannel();
    register(new URL("./ts-hooks.js", import.meta.url), { data: { port: port2 }, transferList: [port2] });
    port1.unref();
    hooks = port1;
  }
  return hooks;
}

const isTsFile = (f) => /\.(m?ts|tsx)$/.test(f);

// The TypeScript tests, with the mod's sources they import, compiled by tsc: [[source file, JavaScript], ...], or the
// diagnostics when tsc could not
function compileTests(modDir, tsc, tests) {
  const out = tscEmit(modDir, tsc, { rootDir: modDir, files: tests });
  if (out.status !== 0)
    return { problems: out.diagnostics };
  const sources = new Map();
  for (const rel of [...out.files.keys()].filter((r) => /\.m?js$/.test(r)))
    for (const ext of rel.endsWith(".mjs") ? [".mts"] : [".ts", ".tsx"]) {
      const file = path.join(modDir, ...rel.replace(/\.m?js$/, ext).split("/"));
      if (builtName(rel.replace(/\.m?js$/, ext)) === rel && fs.existsSync(file))
        sources.set(file, out.files.get(rel).replace(/\n?\/\/# sourceMappingURL=\S*\s*$/, "\n"));
    }
  return { built: [...sources] };
}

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
  if (isTypeScriptMod(modDir) || tsTests.length) {
    let compiler;
    try {
      compiler = compilerFor(modDir);
    } catch (err) {
      if (!(err instanceof NoCompilerError))
        throw err;
      print(`skipped: ${err.message}`);
      return err.exitCode;
    }
    const port = tsHooks();
    if (compiler.kind === "tsc") {
      if (isTypeScriptMod(modDir)) {
        const code = await build({ modDir, print });   // (the fake game runs dist/, as the game does)
        if (code)
          return code;
      }
      if (tsTests.length) {
        const { built, problems } = compileTests(modDir, compiler.tsc, tsTests);
        if (problems) {
          print(`not ok - tsc could not compile the tests:\n${problems}`);
          return 1;
        }
        port.postMessage(built);
      }
    } else {
      runFromSources(modDir);
      print(`no tsc: the mod and its tests compiled on the fly with ${compiler.name}, the fake game running src/`);
    }
  }
  let passed = 0;
  let failed = 0;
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
    for (const [name, fn] of Object.entries(tests)) {
      if (filter && !name.includes(filter))
        continue;
      const game = new FakeGame({ modDir, manifest, echo });
      try {
        if (typeof fn !== "function")
          throw new Error("not a function");
        await fn(game, assert);
        passed++;
        print(`ok - ${rel}: ${name}`);
      } catch (err) {
        failed++;
        print(`not ok - ${rel}: ${name}`);
        print(String(err.stack ?? err).split("\n").map((l) => "    " + l).join("\n"));
      } finally {
        game.stop();
      }
    }
  }
  print(`${passed} passed, ${failed} failed`);
  return failed ? 1 : 0;
}
