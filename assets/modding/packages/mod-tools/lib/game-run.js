// A mod's tests in the real game (docs/modding/testing.md): the test files the game's test mode runs, and the run itself,
// the game started in its test mode (`longshot --mod-tests <folder>`, game/crates/longshot-game/src/mod_tests.rs; through the PC's job queue
// inside a Longshot checkout: scripts/dev.py game-tests), its results printed as a fake-game run prints them. No node:vm
// (lib/game-test.js, the fake game's side, re-exports these): `longshot mod test --game` runs this under the game exe.

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { spawnSync } from "node:child_process";
import { readManifest } from "./manifest.js";
import { listFiles } from "./compile.js";

// ---- the test files the game runs ----

/** What the game's test mode takes for a test file (game/crates/script/src/testing.rs is_test_file) */
const GAME_TEST_FILE = /\.test\.(m?ts|tsx|m?js)$/;

/**
 * The mod's test files as the game's test mode finds them (game/crates/script/src/testing.rs find_tests): test/**\/*.test.ts (and
 * .mts, .tsx, .js, .mjs), no dot names or node_modules, four folders deep at most, sorted. The game runs them as they
 * are, compiling a TypeScript one as it loads it as it does the mod's src/: nothing is built first.
 * @returns {string[]} the files, relative to the mod ("test/heart.test.ts")
 */
export function gameTestFiles(modDir) {
  modDir = path.resolve(modDir);
  const dir = path.join(modDir, "test");
  if (!fs.existsSync(dir))
    return [];
  return listFiles(dir)
    .map((file) => path.relative(modDir, file).split(path.sep).join("/"))
    .filter((rel) => GAME_TEST_FILE.test(rel) && rel.split("/").length <= 6)
    .sort();
}

// ---- the run in the game ----

/** The game's executable in a game folder (or the file itself) */
export function gameExecutable(game) {
  const s = fs.existsSync(game) ? fs.statSync(game) : null;
  if (s && s.isFile())
    return game;
  const names = process.platform === "win32" ? ["bin/longshot.exe", "longshot.exe"] : ["bin/longshot", "longshot"];
  for (const n of names)
    if (fs.existsSync(path.join(game, n)) && fs.statSync(path.join(game, n)).isFile())
      return path.join(game, n);
  return null;
}

/** The Longshot checkout a folder is in (its scripts/dev.py and game/modapi/), or null. What it finds is only a name: gameCommand runs a
    checkout's dev.py only when it is a trusted one (trustedCheckout) */
export function longshotCheckout(from) {
  for (let d = path.resolve(from); ; d = path.dirname(d)) {
    if (fs.existsSync(path.join(d, "scripts", "dev.py")) && fs.existsSync(path.join(d, "game", "modapi")))
      return d;
    if (path.dirname(d) === d)
      return null;
  }
}

const isCheckout = (d) => !!d && fs.existsSync(path.join(d, "scripts", "dev.py")) && fs.existsSync(path.join(d, "game", "modapi"));
const real = (d) => {
  try {
    return fs.realpathSync(d);
  } catch {
    return path.resolve(d);
  }
};

/** The checkout these tools come from (lib/ is assets/modding/packages/mod-tools/lib in it), or null (the npm package, the game exe's) */
function toolsCheckout() {
  try {
    const here = import.meta.url.startsWith("file:") ? fileURLToPath(import.meta.url) : import.meta.url;
    const d = path.resolve(path.dirname(here), "..", "..", "..", "..", "..");   // (lib, mod-tools, packages, modding, assets)
    return isCheckout(d) ? d : null;
  } catch {
    return null;
  }
}

/**
 * The checkout whose scripts/dev.py a run in the game may go through, or null (audit N12: a folder's scripts/dev.py found by
 * walking up is a stranger's code when the mod is a stranger's repository): the one LONGSHOT_CHECKOUT names, else the one
 * these tools come from when the mod is in it. Never one found by the mod's folder alone
 */
export function trustedCheckout(modDir, env = process.env) {
  if (env.LONGSHOT_CHECKOUT)
    return isCheckout(path.resolve(env.LONGSHOT_CHECKOUT)) ? path.resolve(env.LONGSHOT_CHECKOUT) : null;
  const own = toolsCheckout(), found = longshotCheckout(modDir);
  return own && found && real(own) === real(found) ? found : null;
}

/**
 * The command a run in the game is: for a mod in the Longshot checkout these tools come from, or with LONGSHOT_CHECKOUT
 * naming one, that checkout's dev.py game-tests (the PC's job queue, a save of the repository's, the results waited for);
 * else the game itself in its test mode.
 * @returns {{cmd: string, args: string[], env: object, results: string|null, via: string}}
 */
export function gameCommand({ modDir, game, save, window = false, checkout = trustedCheckout(modDir) }) {
  modDir = path.resolve(modDir);
  if (checkout) {
    const args = ["-I", path.join(checkout, "scripts", "dev.py"), "game-tests", modDir, "--json"];
    if (game)
      args.push("--runtime", path.resolve(game));
    if (save)
      args.push("--save", save);
    if (window)
      args.push("--window");
    return { cmd: process.platform === "win32" ? "python" : "python3", args, env: {}, results: null, via: "dev.py game-tests" };
  }
  if (!game)
    throw new Error("--game: the game folder to run the tests in (it holds longshot or bin/longshot)");
  const exe = gameExecutable(path.resolve(game));
  if (!exe)
    throw new Error(`--game ${game}: no longshot executable there`);
  const folder = path.basename(path.dirname(exe)) === "bin" ? path.dirname(path.dirname(exe)) : path.dirname(exe);
  // (headless unless asked: a test run needs no window, and no one has to watch it)
  const env = { ...(save ? { HOS_MOD_TESTS_SAVE: save } : {}), ...(window ? {} : { HOS_HEADLESS: "1" }) };
  return { cmd: exe, args: ["--mod-tests", modDir], env,
    results: path.join(folder, "logs", "mod-tests", "results.json"), via: "the game's test mode" };
}

/** The results' lines, as a fake-game run prints its own */
export function printResults(results, print) {
  for (const m of results.mods ?? []) {
    if (m.error)
      print(`not ok - ${m.mod}: ${m.error}`);
    for (const t of m.tests ?? []) {
      if (t.status === "passed")
        print(`ok - ${t.file}: ${t.name}`);
      else if (t.status === "skipped")
        print(`ok - ${t.file}: ${t.name} # skip ${t.message}`);
      else {
        print(`not ok - ${t.file}: ${t.name}`);
        print(String(t.stack || t.message).split("\n").map((l) => "    " + l).join("\n"));
      }
    }
  }
  print(`${results.passed} passed, ${results.failed} failed${results.skipped ? `, ${results.skipped} skipped` : ""} `
    + "(in the game)");
}

/**
 * `longshot-mod test --game <game folder>`: the game started in its test mode, which compiles the mod's src/ and test/
 * itself as it loads them (nothing is built here), the results printed. Returns the exit code: 0 passed, 1 failed, 2
 * the run did not finish.
 */
export async function runGameTests({ modDir = ".", game, save, window = false, print = (l) => console.log(l),
  spawnFn = null } = {}) {
  modDir = path.resolve(modDir);
  const { manifest } = readManifest(modDir);
  print(`${manifest.id}: tests in the game${game ? ` (${game})` : ""}`);
  const files = gameTestFiles(modDir);
  if (!files.length) {
    print(`no tests: put *.test.ts (or *.test.js) files in ${path.join(modDir, "test")}`);
    return 1;
  }
  print(`${files.length} test file${files.length === 1 ? "" : "s"} (the game compiles them as it loads them)`);
  const c = gameCommand({ modDir, game, save, window });
  print(`starting ${c.via}: ${[c.cmd, ...c.args].join(" ")}`);
  const env = { ...process.env, ...c.env };
  let out = "", code;
  if (spawnFn) {   // (a test's stand-in for the run: node:child_process's spawn's shape)
    const child = spawnFn(c.cmd, c.args, { env, stdio: c.results ? "inherit" : ["ignore", "pipe", "inherit"] });
    if (child.stdout)
      child.stdout.on("data", (d) => { out += d; });
    code = await new Promise((resolve) => child.on("close", (n) => resolve(n ?? 2)));
  } else {   // (spawnSync: Node's and the game exe's alike)
    const r = spawnSync(c.cmd, c.args, { env, stdio: c.results ? "inherit" : ["ignore", "pipe", "inherit"],
      encoding: "utf8", maxBuffer: 64 * 1024 * 1024 });
    if (r.error) {
      print(`${c.cmd} did not start: ${r.error.message}`);
      return 2;
    }
    out = r.stdout ?? "";
    if (r.stderr)
      process.stderr.write(r.stderr);
    code = r.status ?? 2;
  }
  let results = null;
  try {
    results = c.results ? JSON.parse(fs.readFileSync(c.results, "utf8")) : JSON.parse(out.slice(out.indexOf("{")));
  } catch {
    print(`the run left no results (${c.results ?? "dev.py game-tests printed none"}; exit ${code})`);
    return 2;
  }
  printResults(results, print);
  return results.exit ?? (code ? 1 : 0);
}
