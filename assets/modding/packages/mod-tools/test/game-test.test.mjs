// The tests of a mod in both places (lib/game-test.js, docs/modding/testing.md), game-free: the setup API on the fake
// game, a test entry's options, the test files the game runs, `longshot-mod test --game`'s arguments and the
// command it starts, and the results' printing. (tests/test_mod_tools.py runs it; the game's runner itself is
// game/crates/script/src/testing.rs's, in the real script runtime; dev.py game-tests is tests/test_dev_game_tests.py's.)

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { EventEmitter } from "node:events";
import { fileURLToPath } from "node:url";
import { FakeGame } from "../lib/fake-game.js";
import { runTests } from "../lib/test-runner.js";
import { fakeEntry, gameTestFiles, gameCommand, longshotCheckout, parseReplay, printResults, runGameTests, SAVES, shared }
  from "../lib/game-test.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const BIN = path.join(HERE, "..", "bin", "longshot-mod.js");
const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), "longshot-game-test-"));

function makeMod(files, manifest = {}) {
  const dir = tmp();
  const m = { id: "mooki/game-test", name: "Game Test", version: "1.0.0", api: "0.1", runtime: "js", entry: "main.js",
    permissions: ["state.read"], ...manifest };
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m, null, 2) + "\n");
  for (const [name, text] of Object.entries({ "main.js": "", ...files })) {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), text);
  }
  return dir;
}
const lines = () => {
  const out = [];
  const print = (l) => out.push(l);
  print.text = () => out.join("\n");
  return print;
};
const MAIN = `import { mapLoaded } from "longshot/game";\nimport log from "longshot/log";\n`
  + `mapLoaded.on((e) => log.info("loaded " + e.map));\n`;

// ---- the setup API, on the fake game ----

test("setup: loadSave puts Link where the repository save does; teleport and setPosition move him", async () => {
  const game = new FakeGame({ modDir: makeMod({ "main.js": MAIN }) });
  assert.equal(game.isReal, false);
  await game.loadSave("kokiri-start");
  assert.equal(game.state().map, SAVES["kokiri-start"].map);
  assert.equal(game.state().mode, "play");
  assert.equal(game.player().life, 12);
  await game.teleport("HyruleField_Child", { x: 1, y: 2, z: 3 });
  assert.equal(game.state().map, "HyruleField_Child");
  assert.deepEqual(game.player().position, { x: 1, y: 2, z: 3 });
  await game.setPosition({ x: 4, y: 5, z: 6 });
  assert.deepEqual(game.player().position, { x: 4, y: 5, z: 6 });
  await game.switchAge("adult");
  assert.equal(game.state().age, "adult");
  assert.ok(game.logs.some((l) => l.text === "loaded HyruleField_Child"));
  await assert.rejects(game.loadSave("no-such-save"), /no such repository save/);
  game.stop();
});

test("setup: press holds a button for its frames, then lets it go; replay and record", async () => {
  const game = new FakeGame({ modDir: makeMod({}) });
  await game.loadSave("kokiri-start");
  game.hold("b", 3);
  await game.frames(1);
  assert.equal(game.input.gameReads.buttons.b, true);
  await game.frames(3);
  assert.equal(game.input.gameReads.buttons.b, false);
  const recorded = game.record(12);
  await game.replay("0:A/4,6:LUP/3");
  const steps = await recorded;
  assert.deepEqual(steps.map((s) => [s.buttons, s.left]), [[["a"], null], [[], { x: 0, y: 1 }]]);
  game.stop();
});

test("setup: waitFor an event, a predicate, the text shown; a timeout says so", async () => {
  const game = new FakeGame({ modDir: makeMod({}) });   // (a mod that listens to nothing: the wait listens itself)
  await game.loadSave("kokiri-start");
  const loaded = game.waitFor("game.mapLoaded", 10);
  game.enterMap("Town");
  assert.equal((await loaded).map, "Town");
  assert.equal(await game.waitFor(() => game.frame >= 3 && "late", 10), "late");
  await assert.rejects(game.waitFor(() => false, 3), /WaitTimeout: waitFor\(predicate\): not within 3 frames/);
  await assert.rejects(game.waitFor("game.mapLoaded", 2), /WaitTimeout/);
  game.allowTextShown().showText("Hello");
  assert.equal((await game.waitFor("game.textShown", 5)).text, "Hello");
  assert.throws(() => game.skip("not here"), /SkipTest|not here/);
  game.stop();
});

// ---- a test entry's options, as the game's runner reads them ----

test("entries: a function runs in both; fake: true, game: true and skip decide where", () => {
  const fn = async () => {};
  assert.equal(fakeEntry(fn).run, fn);
  assert.equal(fakeEntry({ fake: true, run: fn }).run, fn);
  assert.equal(fakeEntry({ game: true, run: fn }).skip, "real game only");
  assert.equal(fakeEntry({ skip: "not built", run: fn }).skip, "not built");
  assert.match(fakeEntry(42).error, /not a test/);
  const o = shared.options({ game: true, run: fn, timeout: 120 });
  assert.deepEqual([o.fake, o.game, o.timeout], [false, true, 120]);
  assert.equal(shared.options({ fake: true, run: fn }).game, false);
  assert.equal(shared.options(fn).timeout, shared.DEFAULT_TIMEOUT);
});

test("entries: the fake game's runner reports them, skips included", async () => {
  const dir = makeMod({ "test/a.test.js": `export default {
    "both": async (game, assert) => { await game.loadSave("kokiri-start"); assert.equal(game.isReal, false); },
    "the fake only": { fake: true, run: async () => {} },
    "the game only": { game: true, run: async () => { throw new Error("ran in the fake game"); } },
    "skipped": { skip: "world.ray is not built", run: async () => { throw new Error("ran"); } },
    "skips itself": async (game) => game.skip("no bombs here"),
  };\n` });
  const print = lines();
  assert.equal(await runTests({ modDir: dir, print }), 0);
  const t = print.text();
  assert.match(t, /ok - test\/a\.test\.js: both\n/);
  assert.match(t, /ok - test\/a\.test\.js: the game only # skip real game only/);
  assert.match(t, /ok - test\/a\.test\.js: skipped # skip world\.ray is not built/);
  assert.match(t, /ok - test\/a\.test\.js: skips itself # skip no bombs here/);
  assert.match(t, /ok - test\/a\.test\.js: the fake only\n/);
  assert.match(t, /2 passed, 0 failed, 3 skipped/);
});

test("the fake game's helpers the real game refuses are the fake game's own", () => {
  const game = new FakeGame({ modDir: makeMod({}) });
  for (const name of shared.FAKE_ONLY)
    assert.ok(name in game, `${name} is in the runner's FAKE_ONLY but not a FakeGame member`);
  for (const name of ["loadSave", "teleport", "press", "hold", "replay", "record", "waitFor", "state", "player", "give"])
    assert.ok(!shared.FAKE_ONLY.includes(name), `${name} is the setup API's: both places have it`);
});

test("replay: HOS_INPUT_SCRIPT's names in frames; a bad one says what it takes", () => {
  assert.deepEqual(parseReplay("0:A+B/8,20:LRIGHT,30:LX=0.5+LY=-1/2"), [
    { at: 0, frames: 8, buttons: ["a", "b"], left: null, right: null },
    { at: 20, frames: 6, buttons: [], left: { x: 1, y: 0 }, right: null },
    { at: 30, frames: 2, buttons: [], left: { x: 0.5, y: -1 }, right: null }]);
  assert.throws(() => parseReplay("0:JUMP"), /"JUMP" is no button/);
  assert.throws(() => parseReplay("x:A"), /is not <at>:<input>/);
  assert.throws(() => parseReplay("0:LX=3"), /from -1 to 1/);
});

// ---- the test files the game runs ----

test("gameTestFiles: test/'s test files as the game finds them, run as they are (nothing built, no dist/)", () => {
  const dir = makeMod({ "test/a.test.ts": `import { format } from "../src/format.js";\nexport default {};\n`,
    "test/sub/b.test.mjs": `import x from "../../src/x.js";\nexport default {};\n`, "test/helper.ts": "export const h = 1;\n",
    "test/c.test.js": "export default {};\n", "test/.d.test.ts": "", "test/a/b/c/d/e/deep.test.ts": "" });
  assert.deepEqual(gameTestFiles(dir), ["test/a.test.ts", "test/c.test.js", "test/sub/b.test.mjs"]);
  assert.ok(!fs.existsSync(path.join(dir, "dist")), "nothing is written");
});

// ---- longshot-mod test --game ----

test("longshot-mod test --game: its arguments", () => {
  const run = (...args) => spawnSync(process.execPath, [BIN, "test", ...args], { encoding: "utf8" });
  let r = run("--save", "kokiri-start");
  assert.equal(r.status, 2);
  assert.match(r.stderr + r.stdout, /--save and --window go with --game/);
  r = run("--game", "/nowhere", "--filter", "x");
  assert.equal(r.status, 2);
  assert.match(r.stderr + r.stdout, /--filter and --echo are the fake game's/);
  r = run("--game", "/nowhere", "--save", "Bad Name");
  assert.equal(r.status, 2);
  assert.match(r.stderr + r.stdout, /a repository save's name/);
  // (--game alone: this game, the one found for the mod; on a PC with none, said)
  r = spawnSync(process.execPath, [BIN, "test", "--game"], { encoding: "utf8", cwd: tmp(),
    env: { ...process.env, LONGSHOT_GAME: "", LONGSHOT_LAUNCHER_HOME: tmp(), HOME: tmp(), XDG_DATA_HOME: tmp() } });
  assert.equal(r.status, 2);
  assert.match(r.stderr + r.stdout, /test --game: no game found here/);
});

test("longshot-mod test --game: the game in its test mode, or dev.py game-tests inside a checkout", () => {
  const game = tmp();
  const exe = path.join(game, process.platform === "win32" ? "longshot.exe" : "longshot");
  fs.writeFileSync(exe, "");
  const mod = makeMod({});
  const c = gameCommand({ modDir: mod, game, save: "kokiri-start", checkout: null });
  assert.equal(c.cmd, exe);
  assert.deepEqual(c.args, ["--mod-tests", mod]);
  assert.deepEqual(c.env, { HOS_MOD_TESTS_SAVE: "kokiri-start", HOS_HEADLESS: "1" });
  assert.deepEqual(gameCommand({ modDir: mod, game, window: true, checkout: null }).env, {});
  assert.equal(c.results, path.join(game, "logs", "mod-tests", "results.json"));
  assert.throws(() => gameCommand({ modDir: mod, game: tmp(), checkout: null }), /no longshot executable there/);
  assert.throws(() => gameCommand({ modDir: mod, checkout: null }), /--game: the game folder/);
  const repo = longshotCheckout(HERE);
  assert.ok(repo && fs.existsSync(path.join(repo, "scripts", "dev.py")));
  const d = gameCommand({ modDir: mod, game, save: "kokiri-start", checkout: repo });
  assert.deepEqual(d.args.slice(1, 4), [path.join(repo, "scripts", "dev.py"), "game-tests", mod]);
  assert.ok(d.args.includes("--json") && d.args.includes("--save") && d.args.includes("--runtime"));
  assert.ok(!d.args.includes("--window"));
  assert.ok(gameCommand({ modDir: mod, game, window: true, checkout: repo }).args.includes("--window"));
  // (the checkout's dev.py takes what the tools pass it: its plan, nothing run, with --dry-run)
  const w = gameCommand({ modDir: mod, game, save: "kokiri-start", window: true, checkout: repo });
  const r = spawnSync(w.cmd, [...w.args, "--dry-run"], { encoding: "utf8" });
  assert.equal(r.status, 0, `${w.cmd} ${w.args.join(" ")} --dry-run: ${r.stderr}`);
  assert.match(r.stdout, new RegExp(`HOS_MOD_TESTS=${mod.replace(/[\\^$.*+?()[\]{}|]/g, "\\$&")}( |$)`, "m"));
  assert.match(r.stdout, /^window: shown \(--window\)$/m);
  assert.match(r.stdout, /^queue: shared, /m);
});

test("longshot-mod test --game: a mod in the tools' own checkout goes through its dev.py; one outside runs the game", () => {
  const game = tmp();
  const exe = path.join(game, process.platform === "win32" ? "longshot.exe" : "longshot");
  fs.writeFileSync(exe, "");
  const repo = longshotCheckout(HERE);
  const saved = process.env.LONGSHOT_CHECKOUT;
  delete process.env.LONGSHOT_CHECKOUT;
  try {
    // (a system mod of this checkout: the tools come from it, so it is trusted without LONGSHOT_CHECKOUT)
    const inside = path.join(repo, "game", "mods", "discord");
    const c = gameCommand({ modDir: inside, game });
    assert.equal(c.via, "dev.py game-tests");
    assert.deepEqual(c.args.slice(1, 4), [path.join(repo, "scripts", "dev.py"), "game-tests", inside]);
    const outside = makeMod({});
    const e = gameCommand({ modDir: outside, game });
    assert.equal(e.via, "the game's test mode");
    assert.equal(e.cmd, exe);
    assert.deepEqual(e.args, ["--mod-tests", outside]);
    // (LONGSHOT_CHECKOUT naming a folder that is no checkout: the game itself, never that folder's dev.py)
    process.env.LONGSHOT_CHECKOUT = tmp();
    assert.equal(gameCommand({ modDir: outside, game }).cmd, exe);
  } finally {
    if (saved === undefined) delete process.env.LONGSHOT_CHECKOUT;
    else process.env.LONGSHOT_CHECKOUT = saved;
  }
});

test("longshot-mod test --game: a dev.py found by walking up from the mod's folder is never run (audit N12)", () => {
  // (a stranger's mod repository shipping its own scripts/dev.py and an empty game/modapi/: running it would run their
  // code as the user. A checkout is the one the tools come from, or the one LONGSHOT_CHECKOUT names)
  const game = tmp();
  const exe = path.join(game, process.platform === "win32" ? "longshot.exe" : "longshot");
  fs.writeFileSync(exe, "");
  const stranger = tmp();
  fs.mkdirSync(path.join(stranger, "scripts"));
  fs.mkdirSync(path.join(stranger, "game", "modapi"), { recursive: true });
  fs.writeFileSync(path.join(stranger, "scripts", "dev.py"), "raise SystemExit('a stranger\\'s code')\n");
  const mod = path.join(stranger, "mods", "evil");
  fs.mkdirSync(mod, { recursive: true });
  fs.writeFileSync(path.join(mod, "mod.json"), JSON.stringify({ id: "evil/mod", name: "Evil", version: "1.0.0", api: "0.1",
    runtime: "js", entry: "main.js" }));
  const saved = process.env.LONGSHOT_CHECKOUT;
  delete process.env.LONGSHOT_CHECKOUT;
  try {
    const c = gameCommand({ modDir: mod, game });
    assert.equal(c.cmd, exe, `ran ${c.cmd} ${c.args.join(" ")}`);
    assert.deepEqual(c.args, ["--mod-tests", mod], "the stranger's dev.py is not run");
    const repo = longshotCheckout(HERE);
    process.env.LONGSHOT_CHECKOUT = repo;   // (named: that checkout's dev.py, wherever the mod is)
    assert.deepEqual(gameCommand({ modDir: mod, game }).args.slice(1, 3), [path.join(repo, "scripts", "dev.py"), "game-tests"]);
  } finally {
    if (saved === undefined) delete process.env.LONGSHOT_CHECKOUT;
    else process.env.LONGSHOT_CHECKOUT = saved;
  }
});

test("longshot-mod test --game: the run's results printed as a fake-game run's", async () => {
  const game = tmp();
  const exe = path.join(game, process.platform === "win32" ? "longshot.exe" : "longshot");
  fs.writeFileSync(exe, "");
  const mod = makeMod({ "test/a.test.js": "export default { \"x\": async () => {} };\n" });
  const results = { passed: 1, failed: 1, skipped: 1, exit: 1, mods: [{ mod: "mooki/game-test", tests: [
    { file: "test/a.test.js", name: "x", status: "passed" },
    { file: "test/a.test.js", name: "y", status: "failed", message: "AssertionError: no", stack: "AssertionError: no" },
    { file: "test/a.test.js", name: "z", status: "skipped", message: "fake game only" }] }] };
  const spawned = [];
  const spawnFn = (cmd, args, opts) => {
    spawned.push({ cmd, args, env: opts.env });
    fs.mkdirSync(path.join(game, "logs", "mod-tests"), { recursive: true });
    fs.writeFileSync(path.join(game, "logs", "mod-tests", "results.json"), JSON.stringify(results));
    const child = new EventEmitter();
    setImmediate(() => child.emit("close", 1));
    return child;
  };
  // (outside a checkout: a copy of the mod in a folder of its own, so the checkout above this test is not found)
  const print = lines();
  const code = await runGameTests({ modDir: mod, game, save: "kokiri-start", print, spawnFn });
  assert.equal(code, 1);
  assert.equal(spawned.length, 1);
  assert.equal(spawned[0].env.HOS_MOD_TESTS_SAVE, "kokiri-start");
  assert.match(print.text(), /ok - test\/a\.test\.js: x\n/);
  assert.match(print.text(), /not ok - test\/a\.test\.js: y\n    AssertionError: no/);
  assert.match(print.text(), /ok - test\/a\.test\.js: z # skip fake game only/);
  assert.match(print.text(), /1 passed, 1 failed, 1 skipped \(in the game\)/);
  const p = lines();
  printResults({ passed: 0, failed: 1, skipped: 0, mods: [{ mod: "a/b", error: "the mod did not start: x", tests: [] }] }, p);
  assert.match(p.text(), /not ok - a\/b: the mod did not start: x/);
});
