// The tests of a mod in both places (docs/modding/testing.md): the same test file (test/*.test.ts, `satisfies Tests`) runs
// against the fake game (`longshot-mod test`) and in the real game (`longshot-mod test --game <game folder>`, the game's
// test mode: `longshot --mod-tests <folder>`, host/modapi/testing.c).
//
// Here:
//   - the setup API on the fake game, the twin of the real game's (modapi/testing/runner.js, copied here as
//     testing-runtime.js): isReal, loadSave, teleport, setPosition, switchAge, press, hold, release, replay, record,
//     waitFor, state, player, actors, give, skip. A test reaches the state it needs with these, and runs in both places;
//   - a test entry's options (a function, or { run, fake, game, timeout, skip }), read as the game reads them;
//   - the build of the tests for the game (test/ to dist/test/, the mod's own imports made to name the built files);
//   - the run in the game: the game started in its test mode (through the PC's job queue inside a Longshot checkout:
//     scripts/dev.py game-tests), its results read and printed as a fake-game run prints them.

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { FakeGame, readManifest } from "./fake-game.js";
import { events as eventPayloads } from "./services.js";
import { builtName, compilerFor, isTypeScript, isTypeScriptMod, listFiles } from "./compile.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));

/** The runner's game-free parts (the replay format, the test entries' options, the results): the game's own source */
export const shared = vm.runInThisContext(fs.readFileSync(path.join(HERE, "testing-runtime.js"), "utf8"),
  { filename: path.join(HERE, "testing-runtime.js") })(null);
export const { parseReplay, toReplay, options: testOptions, FakeOnlyError, SkipTest, WaitTimeout } = shared;

/**
 * The repository's saves (assets/saves/<name>) as the fake game stands in for them: where each one puts Link. The game
 * cannot load a save on request; a run starts from one (HOS_MOD_TESTS_SAVE, dev.py game-tests --save). Map names are
 * the game's own names a repository save's README gives (no game data).
 */
export const SAVES = {
  "kokiri-start": { map: "KokiriForest_Child", age: "child", timeOfDay: 12,
    player: { life: 12, maxLife: 12, rupees: 0 } },
};

// ---- the setup API, on the fake game ----

const DEFAULT_WAIT = 600;

// (what waitFor(event) sees: each payload an event was made with, while a test waits for it; the fake game makes an
//  event's payload only while someone listens, so a wait counts as a listener)
const watched = new WeakMap();
for (const p of Object.keys(eventPayloads)) {
  const make = eventPayloads[p];
  eventPayloads[p] = (game, ...rest) => {
    const v = make(game, ...rest);
    const w = watched.get(game)?.get(p);
    if (w && v !== undefined)
      for (const one of Array.isArray(v) ? v : [v])
        w.push(one);
    return v;
  };
}

function matchesFilter(payload, filter) {
  if (!filter)
    return true;
  const of = (o, k) => (o && typeof o === "object" ? o[k] : undefined);
  return Object.entries(filter).every(([k, v]) => {
    const got = of(payload, k) !== undefined ? of(payload, k) : of(of(payload, "actor"), k);
    return v && typeof v === "object" ? matchesFilter(got, v) : got === v;
  });
}

const originalFrames = FakeGame.prototype.frames;
const setup = {
  isReal: { get() { return false; } },

  // (the frames, one at a time while the setup API holds buttons, waits or records: each frame's pad set first)
  frames: {
    async value(count = 1, opts) {
      const t = this._setup;
      if (!t || (!t.held.length && !t.recording))
        return originalFrames.call(this, count, opts);
      for (let k = 0; k < count; k++) {
        const held = { buttons: {}, left: null, right: null };
        for (let i = t.held.length - 1; i >= 0; i--)
          if (t.frame >= t.held[i].until)
            t.held.splice(i, 1);
        for (const h of t.held) {
          if (t.frame < h.from)
            continue;
          for (const b of h.buttons)
            held.buttons[b] = true;
          held.left = h.left ?? held.left;
          held.right = h.right ?? held.right;
        }
        const base = t.base;
        this.input.setPad({ buttons: { ...base.buttons, ...held.buttons }, left: held.left ?? base.left,
          right: held.right ?? base.right });
        await originalFrames.call(this, 1, opts);
        t.frame++;
        if (t.recording) {
          const r = this.input.gameReads;
          t.recording.frames.push({ buttons: { ...r.buttons }, left: { ...r.left }, right: { ...r.right } });
        }
      }
      if (!t.held.length)
        this.input.setPad(t.base);
      return this;
    },
  },

  state: { value() { return { ...structuredClone(this._state), frame: this.frame }; } },
  player: { value() { return this._player ? { ...structuredClone(this._player), frame: this.frame } : null; } },
  actors: { value(query = {}) { return this._actorInfos(query); } },
  give: { value(item, count = 1) { return this._grantItem(item, { count }); } },
  skip: { value(reason) { throw new SkipTest(reason); } },

  loadSave: {
    async value(name) {
      const s = SAVES[name];
      if (!s)
        throw new Error(`loadSave("${name}"): no such repository save (assets/saves/: ${Object.keys(SAVES).join(", ")})`);
      if (this.saveSlot === null)
        this.loadSlot(0);   // (a save is in a slot: storage.save.slot() answers 0, as a run from it does)
      this.enterMap(s.map, { age: s.age, timeOfDay: s.timeOfDay }).setPlayer(s.player);
      await this.frames(1);   // (started, and a frame in play: what comes next is a change from the save, as in the game)
      return this;
    },
  },
  teleport: {
    async value(map, position) {
      if (!this.started)
        await this.start();
      if (this._state.map !== map)
        this.enterMap(map, { age: this._state.age ?? "child", timeOfDay: this._state.timeOfDay ?? 12 });
      if (position)
        this.setPlayer({ position });
      await this.frames(1);
      return this;
    },
  },
  setPosition: {
    async value(position) {
      if (!this._player)
        throw new Error("setPosition(): Link is not there (the title screen): loadSave() or teleport() first");
      this.setPlayer({ position });
      await this.frames(1);
      return this;
    },
  },
  switchAge: {
    async value(age) {
      if (this._state.map === null)
        throw new Error("switchAge(): not in play: loadSave() or teleport() first");
      if (this._state.age !== age)
        this.enterMap(this._state.map, { age, timeOfDay: this._state.timeOfDay ?? 12 });
      await this.frames(1);
      return this;
    },
  },
  press: {
    async value(button, frames = shared.PRESS_FRAMES) {
      holdOn(this, { buttons: [button] }, frames);
      await this.frames(frames + 1);
      return this;
    },
  },
  hold: { value(button, frames = shared.PRESS_FRAMES) { holdOn(this, { buttons: [button] }, frames); return this; } },
  release: { value() { setupOf(this).held.length = 0; return this; } },
  replay: {
    async value(script) {
      const steps = parseReplay(script);
      const t = setupOf(this);
      for (const s of steps)
        t.held.push({ from: t.frame + s.at, until: t.frame + s.at + s.frames, buttons: s.buttons, left: s.left,
          right: s.right });
      const end = steps.reduce((m, s) => Math.max(m, s.at + s.frames), 0);
      await this.frames(end + 1);
      return this;
    },
  },
  record: {
    async value(frames) {
      const t = setupOf(this);
      if (t.recording)
        throw new Error("record(): one recording at a time");
      t.recording = { frames: [] };
      try {
        await this.frames(frames);
        return toReplay(t.recording.frames);
      } finally {
        t.recording = null;
      }
    },
  },
  waitFor: {
    async value(what, timeoutFrames = DEFAULT_WAIT, filter) {
      if (typeof what === "function") {
        for (let k = 0; k <= timeoutFrames; k++) {
          const v = what();
          if (v)
            return v;
          await this.frames(1);
        }
        throw new WaitTimeout("waitFor(predicate)", timeoutFrames);
      }
      if (typeof what !== "string" || !/^[a-z]+(\.[a-zA-Z]+)+$/.test(what))
        throw new TypeError("waitFor(event, timeoutFrames): an event's name (\"actors.damaged\") or a predicate");
      if (what === "game.textShown") {   // (a filter, not an event: the texts the game showed since)
        const from = this.texts.length;
        for (let k = 0; k <= timeoutFrames; k++) {
          const t = this.texts.slice(from).find((x) => matchesFilter(x, filter));
          if (t)
            return { text: t.text, shown: t.shown, frame: t.frame };
          await this.frames(1);
        }
        throw new WaitTimeout(`waitFor("${what}")`, timeoutFrames);
      }
      if (!(what in eventPayloads))
        throw new TypeError(`waitFor("${what}"): no such event in the API`);
      if (!watched.has(this))
        watched.set(this, new Map());
      const seen = [];
      watched.get(this).set(what, seen);
      this._subscribers.set(what, (this._subscribers.get(what) ?? 0) + 1);
      try {
        for (let k = 0; k <= timeoutFrames; k++) {
          const hit = seen.find((p) => matchesFilter(p, filter));
          if (hit)
            return hit;
          await this.frames(1);
        }
        throw new WaitTimeout(`waitFor("${what}")`, timeoutFrames);
      } finally {
        watched.get(this).delete(what);
        this._subscribers.set(what, Math.max(0, (this._subscribers.get(what) ?? 1) - 1));
      }
    },
  },
};
function setupOf(game) {
  if (!game._setup) {
    const r = game.input.gameReads;
    game._setup = { frame: 0, held: [], recording: null,
      base: { buttons: { ...r.buttons }, left: { ...r.left }, right: { ...r.right } } };
  }
  return game._setup;
}
function holdOn(game, input, frames) {
  const t = setupOf(game);
  t.held.push({ from: t.frame, until: t.frame + frames, buttons: input.buttons, left: input.left ?? null,
    right: input.right ?? null });
}
for (const [name, d] of Object.entries(setup))
  if (name === "frames" || !(name in FakeGame.prototype))
    Object.defineProperty(FakeGame.prototype, name, { configurable: true, ...d });

/** A test entry, run against the fake game: what it was, as the runner of test-runner.js reports it */
export function fakeEntry(entry) {
  const o = testOptions(entry);
  if (o.error)
    return { error: o.error };
  if (!o.fake)
    return { skip: "real game only" };
  if (o.skip)
    return { skip: o.skip };
  return { run: o.run };
}

// ---- the build of the tests for the game ----

/**
 * test/**\/*.test.ts (and .js) to dist/test/, as the build compiles src/ (one module a file): an import of the mod's own
 * src/ ("../src/format.js") names the built file there ("../format.js"). Run after `build` (which replaces dist/).
 * @returns {string[]} the files written, relative to the mod
 */
export function buildTests(modDir) {
  modDir = path.resolve(modDir);
  const out = [];
  const dir = path.join(modDir, "test");
  if (!fs.existsSync(dir))
    return out;
  const compiler = isTypeScriptMod(modDir) || listFiles(dir).some(isTypeScript) ? compilerFor(modDir) : null;
  for (const file of listFiles(dir)) {
    const rel = path.relative(dir, file).split(path.sep).join("/");
    if (!/\.test\.m?[jt]sx?$/.test(rel) && !/\.m?[jt]sx?$/.test(rel))
      continue;
    if (/\.d\.m?ts$/.test(rel))
      continue;
    let code = fs.readFileSync(file, "utf8");
    if (isTypeScript(file))
      code = compiler.compile(code, file);
    code = code.replace(/(\bfrom\s*|\bimport\s*\(?\s*)(["'])((?:\.\.\/)+)src\//g, (_, kw, q, ups) => `${kw}${q}${ups}`);
    const target = path.join(modDir, "dist", "test", builtName(rel));
    fs.mkdirSync(path.dirname(target), { recursive: true });
    fs.writeFileSync(target, code);
    out.push(path.relative(modDir, target).split(path.sep).join("/"));
  }
  return out;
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

/** The Longshot checkout a folder is in (its scripts/dev.py), or null */
export function longshotCheckout(from) {
  for (let d = path.resolve(from); ; d = path.dirname(d)) {
    if (fs.existsSync(path.join(d, "scripts", "dev.py")) && fs.existsSync(path.join(d, "host", "modapi")))
      return d;
    if (path.dirname(d) === d)
      return null;
  }
}

/**
 * The command a run in the game is: inside a Longshot checkout, dev.py game-tests (the PC's job queue, a save of the
 * repository's, the results waited for); else the game itself in its test mode.
 * @returns {{cmd: string, args: string[], env: object, results: string|null, via: string}}
 */
export function gameCommand({ modDir, game, save, window = false, checkout = longshotCheckout(modDir) }) {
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
 * `longshot-mod test --game <game folder>`: the mod built (src/ and test/), the game started in its test mode, the
 * results printed. Returns the exit code: 0 passed, 1 failed, 2 the run did not finish.
 */
export async function runGameTests({ modDir = ".", game, save, window = false, print = (l) => console.log(l),
  spawnFn = spawn } = {}) {
  modDir = path.resolve(modDir);
  const { manifest } = readManifest(modDir);
  print(`${manifest.id}: tests in the game${game ? ` (${game})` : ""}`);
  if (isTypeScriptMod(modDir)) {
    const { build } = await import("./build.js");
    const code = await build({ modDir, print });
    if (code)
      return code;
  }
  const built = buildTests(modDir);
  if (!built.length) {
    print(`no tests: put *.test.ts (or *.test.js) files in ${path.join(modDir, "test")}`);
    return 1;
  }
  print(`${built.length} test file${built.length === 1 ? "" : "s"} built to dist/test/`);
  const c = gameCommand({ modDir, game, save, window });
  print(`starting ${c.via}: ${[c.cmd, ...c.args].join(" ")}`);
  const child = spawnFn(c.cmd, c.args, { env: { ...process.env, ...c.env }, stdio: c.results ? "inherit" : ["ignore", "pipe", "inherit"] });
  let out = "";
  if (child.stdout)
    child.stdout.on("data", (d) => { out += d; });
  const code = await new Promise((resolve) => child.on("close", (n) => resolve(n ?? 2)));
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
