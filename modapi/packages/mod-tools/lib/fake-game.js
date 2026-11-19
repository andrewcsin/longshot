// The fake game (spec 13): the modding API with no game behind it. A mod's script runs in its own realm with only
// `longshot` (lib/prelude.js), against state a test scripts, and its events fire when the test steps frames. It
// follows lib/schema.json, generated from modapi/schema, and refuses to start when its services do not match it.
//
// Needs node:vm's SourceTextModule: run under `node --experimental-vm-modules` (bin/longshot-mod.js does that).
//
// node:vm is NOT a security boundary. The realm gives a mod the game's language and API, so a mod that passes here
// behaves the same in the game, but a hostile mod can still reach Node from it. Run the tests of mods you trust only.
//
// Nothing here comes from the game. Map and flag names in tests are whatever the test says.

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { randomUUID } from "node:crypto";
import { fileURLToPath, pathToFileURL } from "node:url";
import { checkValue, zeroOf } from "./values.js";
import { ApiError, events as eventPayloads, services } from "./services.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));

/** lib/schema.json: the API this fake game implements. */
export const schema = JSON.parse(fs.readFileSync(path.join(HERE, "schema.json"), "utf8"));
const PRELUDE = fs.readFileSync(path.join(HERE, "prelude.js"), "utf8").trim();

const FUNCTIONS = new Map(schema.namespaces.flatMap((n) => n.functions.map((f) => [f.path, f])));
const EVENTS = new Map(schema.namespaces.flatMap((n) => n.events.map((e) => [e.path, e])));
const FEATURES = new Set(schema.features.map((f) => f.name));
const PERMISSIONS = new Set(schema.permissions.map((p) => p.name));
const RECORDS = new Map(schema.records.map((r) => [r.name, r]));

// The fake must implement the schema exactly: a function or event added there and not here fails loudly.
(function matchSchema() {
  const problems = [];
  for (const p of FUNCTIONS.keys())
    if (!(p in services))
      problems.push(`longshot.${p} has no fake in lib/services.js`);
  for (const p of Object.keys(services))
    if (!FUNCTIONS.has(p))
      problems.push(`lib/services.js fakes ${p}, which the schema does not have`);
  for (const p of EVENTS.keys())
    if (!(p in eventPayloads))
      problems.push(`event ${p} has no payload in lib/services.js`);
  for (const p of Object.keys(eventPayloads))
    if (!EVENTS.has(p))
      problems.push(`lib/services.js has a payload for ${p}, which the schema does not have`);
  if (problems.length)
    throw new Error(`the fake game does not match API ${schema.version}:\n  ${problems.join("\n  ")}`);
})();

const ID = /^[a-z0-9][a-z0-9._-]*\/[a-z0-9][a-z0-9._-]*$/;

/**
 * Reads and checks a mod's mod.json (spec 5.2) as far as scripts need it.
 * @returns {{manifest: object, warnings: string[]}}
 */
export function readManifest(modDir) {
  const file = path.join(modDir, "mod.json");
  let manifest;
  try {
    manifest = JSON.parse(fs.readFileSync(file, "utf8"));
  } catch (err) {
    throw new Error(`${file}: ${err.code === "ENOENT" ? "not found (run longshot-mod in the mod's folder)" : err.message}`);
  }
  const problems = [];
  const warnings = [];
  if (typeof manifest.id !== "string" || !ID.test(manifest.id))
    problems.push(`"id" must be "owner/name" in lower case, such as "mooki/heart-tracker"`);
  if (manifest.runtime !== "js")
    problems.push(`"runtime" must be "js" for a mod with a script`);
  if (typeof manifest.entry !== "string" || !/\.m?js$/.test(manifest.entry))
    problems.push(`"entry" must name the mod's JavaScript module, such as "main.js"`);
  if (typeof manifest.api !== "string" || !/^\d+\.\d+$/.test(manifest.api))
    problems.push(`"api" must be the API version the mod was written for, such as "${schema.version}"`);
  else if (manifest.api !== schema.version)
    warnings.push(`mod.json says "api": "${manifest.api}"; this fake game is API ${schema.version}, and while the `
      + "API is 0.x a minor version may break (spec 14.1)");
  const perms = manifest.permissions ?? [];
  if (!Array.isArray(perms) || perms.some((p) => typeof p !== "string"))
    problems.push(`"permissions" must be a list of strings`);
  else
    for (const p of perms)
      if (!PERMISSIONS.has(p))
        warnings.push(`permission "${p}" is not in API ${schema.version}; the fake game grants nothing for it`);
  for (const f of manifest.requires ?? [])
    if (!FEATURES.has(f))
      warnings.push(`"requires" names "${f}", which API ${schema.version} does not have: the game would keep the mod off`);
  if (problems.length)
    throw new Error(`${file}:\n  ${problems.join("\n  ")}`);
  return { manifest, warnings };
}

function inside(root, file) {
  const resolved = path.resolve(file);
  const rel = path.relative(root, resolved);
  if (rel.startsWith("..") || path.isAbsolute(rel))
    throw new Error(`${file}: outside the mod's folder`);
  if (!fs.existsSync(resolved) || !fs.statSync(resolved).isFile())
    throw new Error(`${resolved}: no such file (imports name the file exactly, with its extension)`);
  return resolved;
}

const tick = () => new Promise((resolve) => setImmediate(resolve));

// How long the mod's entry or one round of listeners may run before it counts as a fault. Far above the game's
// 5 ms a callback (spec 7.5): this catches a loop that never ends, not a slow frame.
const RUN_LIMIT_MS = 2000;

export class FakeGame {
  /**
   * @param {object} [options]
   * @param {string} [options.modDir]    the mod's folder (with mod.json); default the current folder
   * @param {object} [options.manifest]  use this instead of reading mod.json
   * @param {string[]} [options.grant]   the permissions granted; default the manifest's "permissions"
   * @param {boolean} [options.strict]   a callback that throws fails the frame (default); false: count faults the
   *                                     way the game does and stop the mod after 3 in a minute (spec 7.5)
   * @param {number} [options.dt]        seconds per game frame (default 1/60)
   * @param {boolean} [options.echo]     also print the mod's log lines
   */
  constructor(options = {}) {
    this.modDir = path.resolve(options.modDir ?? ".");
    if (options.manifest) {
      this.manifest = options.manifest;
      this.warnings = [];
    } else {
      const { manifest, warnings } = readManifest(this.modDir);
      this.manifest = manifest;
      this.warnings = warnings;
    }
    this.granted = new Set();
    this.grant(...(options.grant ?? (this.manifest.permissions ?? []).filter((p) => PERMISSIONS.has(p))));
    this.strict = options.strict ?? true;
    this.dt = options.dt ?? 1 / 60;
    this.echo = options.echo ?? false;
    this.removed = new Set();

    /** Game frames so far. */
    this.frame = 0;
    /** Seconds of fake time so far. */
    this.time = 0;
    this.lastDt = 0;
    /** Every line the mod logged: {level, text, frame}. */
    this.logs = [];
    /** Every fault: {frame, where, name, message, stack}. */
    this.faults = [];
    this.started = false;
    this.stopped = false;

    this._state = { mode: "title", map: null, age: null, timeOfDay: null };
    this._version = { build: "0000000000000000000000000000000000000000", longshot: "0.0.0-fake" };
    this._player = zeroOf(schema, { kind: "record", name: "Player" });
    this._flags = new Map();
    this._subscribers = new Map();
    this._logWindow = { second: -1, lines: 0 };
    this._faultsReported = 0;
  }

  // ---- what a test scripts ----

  /** Grants permissions (names from the API's permission table). */
  grant(...permissions) {
    for (const p of permissions) {
      if (!PERMISSIONS.has(p))
        throw new Error(`grant: "${p}" is not a permission of API ${schema.version}`);
      this.granted.add(p);
    }
    return this;
  }

  /** Takes permissions back, as the player can in the Mods tab. */
  revoke(...permissions) {
    for (const p of permissions)
      this.granted.delete(p);
    return this;
  }

  /** Makes this fake build lack features, as a game build whose hook site is not mapped yet does. */
  removeFeature(...features) {
    for (const f of features) {
      if (!FEATURES.has(f))
        throw new Error(`removeFeature: "${f}" is not a feature of API ${schema.version}`);
      this.removed.add(f);
    }
    return this;
  }

  /** Changes the game's state: {mode, map, age, timeOfDay}. */
  setState(partial) {
    const next = { ...this._state, ...partial };
    const err = checkValue(schema, { kind: "record", name: "GameState" }, next, "setState");
    if (err)
      throw new Error(err);
    this._state = next;
    return this;
  }

  /** Changes Link: {present, pos, vel, life, maxLife, rupees, wallet}; pos and vel may be partial. */
  setPlayer(partial) {
    const next = { ...this._player, ...partial };
    for (const k of ["pos", "vel"])
      if (partial[k])
        next[k] = { ...this._player[k], ...partial[k] };
    const err = checkValue(schema, { kind: "record", name: "Player" }, next, "setPlayer");
    if (err)
      throw new Error(err);
    this._player = next;
    return this;
  }

  /** Puts Link in a map: mode "play", the map, his age, and present. */
  enterMap(map, { age = "child", timeOfDay = 12 } = {}) {
    this.setState({ mode: "play", map, age, timeOfDay });
    return this.setPlayer({ present: true });
  }

  /** Back to the title screen: no map, no Link. */
  toTitle() {
    this._state = { mode: "title", map: null, age: null, timeOfDay: null };
    this._player = zeroOf(schema, { kind: "record", name: "Player" });
    return this;
  }

  /** Sets a flag; a flag exists in the fake game's name list once set. */
  setFlag(name, value) {
    if (typeof name !== "string" || !Number.isSafeInteger(value))
      throw new Error("setFlag(name, value): a name and a whole number (a switch is 0 or 1)");
    this._flags.set(name, value);
    return this;
  }

  /** The build and the Longshot release game.version() reports. */
  setVersion(partial) {
    this._version = { ...this._version, ...partial };
    return this;
  }

  /** Whether a feature exists here: it and every namespace above it. */
  hasFeature(name) {
    if (!FEATURES.has(name))
      return false;
    const parts = name.split(".");
    for (let i = 1; i <= parts.length; i++) {
      const prefix = parts.slice(0, i).join(".");
      if (this.removed.has(prefix))
        return false;
    }
    return true;
  }

  // ---- running the mod ----

  /** Loads the mod: its realm, the prelude, then its entry module. Done by the first frames() when not called. */
  async start() {
    if (this.started)
      return this;
    this.started = true;
    // A context of its own, whose global is not an object of the host's realm (a contextified {} would let
    // globalThis.constructor reach the host's Function). DONT_CONTEXTIFY where Node has it, a null-prototype
    // object before that.
    const contextOptions = { name: `mod ${this.manifest.id}`, codeGeneration: { strings: false, wasm: false } };
    const context = vm.constants?.DONT_CONTEXTIFY
      ? vm.createContext(vm.constants.DONT_CONTEXTIFY, contextOptions)
      : vm.createContext(Object.create(null), contextOptions);
    this._context = context;
    this._dispatchName = `__longshot_dispatch_${randomUUID().replace(/-/g, "")}`;
    const wrapper = new vm.Script(
      `(function () { "use strict"; const checkValue = ${checkValue.toString()};\nreturn (\n${PRELUDE}\n); })()`,
      { filename: path.join(HERE, "prelude.js") });
    const prelude = wrapper.runInContext(context);
    this._realm = prelude(JSON.stringify(schema), (op, a, b) => this._bridge(op, a, b), this._dispatchName);

    if (typeof vm.SourceTextModule !== "function")
      throw new Error("the fake game needs node --experimental-vm-modules (longshot-mod test passes it)");
    const modules = new Map();
    const load = (file) => {
      if (!modules.has(file))
        modules.set(file, new vm.SourceTextModule(fs.readFileSync(file, "utf8"), {
          context,
          identifier: pathToFileURL(file).href,
        }));
      return modules.get(file);
    };
    const linker = async (specifier, referencing) => {
      if (specifier.startsWith("mod:"))
        throw new Error(`import "${specifier}": other mods are not in the fake game yet`);
      if (!specifier.startsWith("./") && !specifier.startsWith("../"))
        throw new Error(`import "${specifier}" in ${referencing.identifier}: a mod imports its own files by relative `
          + `path and other mods as "mod:owner/name"; nothing else resolves (spec 7.2). Bundle npm packages first`);
      const from = path.dirname(fileURLToPath(referencing.identifier));
      return load(inside(this.modDir, path.join(from, specifier)));
    };
    const entry = load(inside(this.modDir, path.join(this.modDir, this.manifest.entry)));
    try {
      await entry.link(linker);
      await entry.evaluate({ timeout: RUN_LIMIT_MS });
    } catch (err) {
      throw this._hostError(err, "while loading the mod");
    }
    await tick();
    this._throwNewFaults();
    return this;
  }

  /**
   * Steps game frames. Each fires the phases' events in their order (for API 0.1: `frame`, then `update`, at the
   * main thread's window acquire), then lets the mod's promises settle.
   */
  async frames(count = 1, { dt } = {}) {
    await this.start();
    const order = schema.phases.flatMap((phase) => [...EVENTS.values()]
      .filter((e) => e.phase === phase.name).sort((a, b) => a.order - b.order));
    for (let i = 0; i < count && !this.stopped; i++) {
      this.frame += 1;
      this.lastDt = dt ?? this.dt;
      this.time += this.lastDt;
      for (const e of order) {
        if (this.stopped || !this._subscribers.get(e.path))
          continue;  // (an event builds no payload when nothing listens)
        if ((e.permission !== "none" && !this.granted.has(e.permission)) || !this.hasFeature(e.feature))
          continue;  // (revoked, or the build lacks it: nothing more is delivered)
        const payload = eventPayloads[e.path](this);
        const err = checkValue(schema, { kind: "record", name: e.payload }, payload, `${e.path}'s payload`);
        if (err)
          throw new Error(`fake game: ${err}`);
        let faults;
        try {
          faults = JSON.parse(new vm.Script(
            `globalThis[${JSON.stringify(this._dispatchName)}](${JSON.stringify(e.path)}, ${JSON.stringify(JSON.stringify(payload))})`,
          ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
        } catch (err) {
          faults = [{ name: "Timeout", message: `${e.path}'s listeners ran over ${RUN_LIMIT_MS} ms (${err.message})`,
            stack: "" }];
        }
        for (const fault of faults)
          this._fault(e.path, fault);
      }
      await tick();
      this._throwNewFaults();
    }
    return this;
  }

  /** Stops the mod: every subscription it made ends (spec 7.6). */
  stop() {
    if (this._realm)
      this._realm.dispose();
    this._subscribers.clear();
    this.stopped = true;
    return this;
  }

  // ---- inside ----

  _bridge(op, a, b) {
    try {
      if (op === "call")
        return JSON.stringify({ value: this._call(a, JSON.parse(b)) ?? null });
      if (op === "enter") {
        const f = FUNCTIONS.get(a);
        this._enter(`longshot.${a}`, f.permission, f.feature, f.contexts);
        return "null";
      }
      if (op === "subscribe") {
        const e = EVENTS.get(a);
        this._enter(`longshot.${a.slice(0, a.lastIndexOf("."))}.on("${e.name}")`, e.permission, e.feature, ["mod"]);
        this._subscribers.set(a, (this._subscribers.get(a) ?? 0) + 1);
        return "null";
      }
      if (op === "unsubscribe") {
        this._subscribers.set(a, Math.max(0, (this._subscribers.get(a) ?? 0) - 1));
        return "null";
      }
      if (op === "fault") {
        this._fault(a, JSON.parse(b));
        return "null";
      }
      throw new Error(`unknown bridge operation ${op}`);
    } catch (err) {
      if (err instanceof ApiError)
        return JSON.stringify({ error: { name: err.name, message: err.message } });
      // (the fake's own checks of what it returns: in the game this is InternalError, a Longshot bug)
      return JSON.stringify({ error: { name: "InternalError", message: `fake game: ${err.stack}` } });
    }
  }

  _enter(what, permission, feature, contexts) {
    if (this.stopped)
      throw new ApiError("WrongContext", `${what}: the mod is stopped`);
    if (!contexts.includes("mod"))
      throw new ApiError("WrongContext", `${what} cannot be called from the mod's own script`);
    if (permission !== "none" && !this.granted.has(permission))
      throw new ApiError("PermissionDenied",
        `${what} needs the permission "${permission}": add it to mod.json's "permissions"`);
    if (feature && !this.hasFeature(feature))
      throw new ApiError("NotAvailable", `${what}: this game build has no "${feature}" (longshot.has)`);
  }

  _call(fnPath, args) {
    const f = FUNCTIONS.get(fnPath);
    this._enter(`longshot.${fnPath}`, f.permission, f.feature, f.contexts);
    let value = services[fnPath](this, ...args);
    if (!f.returns)
      return undefined;
    value = this._withoutMissing(f.returns, value);
    const err = checkValue(schema, f.returns, value, `longshot.${fnPath}'s result`);
    if (err)
      throw new Error(`fake game: ${err}`);
    return value;
  }

  // A field whose feature this build lacks reads its zero (types.toml's Player).
  _withoutMissing(type, value) {
    const t = type.kind === "optional" ? type.of : type;
    if (t.kind !== "record" || value === null || value === undefined)
      return value;
    const out = { ...value };
    for (const f of RECORDS.get(t.name).fields) {
      if (f.feature && !this.hasFeature(f.feature))
        out[f.name] = zeroOf(schema, f.type);
      else
        out[f.name] = this._withoutMissing(f.type, out[f.name]);
    }
    return out;
  }

  _log(level, parts) {
    const second = Math.floor(this.time);
    if (this._logWindow.second !== second)
      this._logWindow = { second, lines: 0 };
    if (++this._logWindow.lines > 100)
      throw new ApiError("LimitExceeded", "more than 100 log lines in a second (spec 12.6)");
    const line = { level, text: parts.join(" "), frame: this.frame };
    this.logs.push(line);
    if (this.echo)
      console.log(`  [${this.manifest.id} ${level}] ${line.text}`);
  }

  _fault(where, fault) {
    this.faults.push({ frame: this.frame, time: this.time, where, ...fault });
    if (this.strict)
      return;
    const recent = this.faults.filter((f) => this.time - f.time < 60);
    if (recent.length >= 3) {
      this.logs.push({ level: "error", text: `stopped after ${recent.length} faults in a minute`, frame: this.frame });
      this.stop();
    }
  }

  _throwNewFaults() {
    if (!this.strict || this._faultsReported === this.faults.length)
      return;
    const f = this.faults[this._faultsReported];
    this._faultsReported = this.faults.length;
    const err = new Error(`the mod threw in ${f.where} at frame ${f.frame}: ${f.name}: ${f.message}`);
    err.stack = `${err.message}\n${f.stack}`;
    throw err;
  }

  _hostError(err, when) {
    if (err instanceof Error) {  // (the host's own, from the linker: the mod's realm has its own Error)
      err.message = `${err.message} (${when})`;
      return err;
    }
    let d;
    try {
      d = JSON.parse(this._realm.describe(err));
    } catch {
      d = { name: "Error", message: String(err), stack: "" };
    }
    const out = new Error(`${d.name}: ${d.message} (${when})`);
    out.stack = `${out.message}\n${d.stack}`;
    out.apiName = d.name;
    return out;
  }
}
