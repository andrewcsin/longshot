// The fake game (spec 13): the modding API with no game behind it. A mod's script runs in its own realm, where it can
// import the API's modules ("longshot", "longshot/game"...: lib/prelude.js builds them) and nothing else but its own
// files, against state a test scripts, and its events fire when the test steps frames. It follows lib/schema.json,
// generated from modapi/schema, and refuses to start when its services do not match it.
//
// Needs node:vm's SourceTextModule: run under `node --experimental-vm-modules` (bin/longshot-mod.js does that).
//
// node:vm is NOT a security boundary. The realm gives a mod the game's language and API, so a mod that passes here
// behaves the same in the game, but a hostile mod can still reach Node from it. Run the tests of mods you trust only.
//
// Nothing here comes from the game. Map and flag names in tests are whatever the test says.
//
// A TypeScript mod (src/**/*.ts, entry "dist/main.js") runs from its sources: the entry's source (src/main.ts) and
// what it imports are compiled on the fly with the mod's compiler (lib/compile.js), in memory, so its tests need no
// build and never run a stale dist/.

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { randomUUID } from "node:crypto";
import { fileURLToPath, pathToFileURL } from "node:url";
import { checkValue, zeroOf } from "./values.js";
import { compileFile, isTypeScript, isTypeScriptMod, resolveSourceImport, sourceOfBuilt } from "./compile.js";
import { FakeUi } from "./fake-ui.js";
import { ApiError, WRITES, constants as constantValues, events as eventPayloads, itemName, services } from "./services.js";
import { FakeStorage } from "./storage.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));

/** lib/schema.json: the API this fake game implements. */
export const schema = JSON.parse(fs.readFileSync(path.join(HERE, "schema.json"), "utf8"));
const PRELUDE = fs.readFileSync(path.join(HERE, "prelude.js"), "utf8").trim();
// longshot/ui's reconciler: the game's own source (modapi/ui/runtime.js), copied here by modapi/generate.py
const UI_RUNTIME = path.join(HERE, "ui-runtime.js");

const FUNCTIONS = new Map(schema.namespaces.flatMap((n) => n.functions.map((f) => [f.path, f])));
const EVENTS = new Map(schema.namespaces.flatMap((n) => n.events.map((e) => [e.path, e])));
const CONSTANTS = new Map(schema.namespaces.flatMap((n) => n.constants.filter((c) => c.value === null)
  .map((c) => [c.path, c])));
const FEATURES = new Set(schema.features.map((f) => f.name));
const MODULES = new Map(schema.modules.map((m) => [m.name, m]));
const PERMISSIONS = new Set(schema.permissions.map((p) => p.name));
const RECORDS = new Map(schema.records.map((r) => [r.name, r]));
// The flags that are Link's fields (the write ranges' field and maxField): in the fake game they read and write
// setPlayer's values while no test set them with setFlag, as the game's player.state() reads those flags
const PLAYER_FLAGS = new Map(WRITES.ranges.flatMap((r) => [[r.flag, r.field], [r.maxFlag, r.maxField]])
  .filter(([flag, field]) => flag && field));
const FLAG_KINDS = ["bool", "int", "enum", "uint", "float", "text"];

// The fake must implement the schema exactly: a function or event added there and not here fails loudly.
(function matchSchema() {
  const problems = [];
  for (const p of FUNCTIONS.keys())
    if (!(p in services))
      problems.push(`${p} has no fake in lib/services.js`);
  for (const p of Object.keys(services))
    if (!FUNCTIONS.has(p))
      problems.push(`lib/services.js fakes ${p}, which the schema does not have`);
  for (const p of EVENTS.keys())
    if (!(p in eventPayloads))
      problems.push(`event ${p} has no payload in lib/services.js`);
  for (const p of Object.keys(eventPayloads))
    if (!EVENTS.has(p))
      problems.push(`lib/services.js has a payload for ${p}, which the schema does not have`);
  for (const p of CONSTANTS.keys())
    if (!(p in constantValues))
      problems.push(`constant ${p} has no value in lib/services.js`);
  for (const p of Object.keys(constantValues))
    if (!CONSTANTS.has(p))
      problems.push(`lib/services.js has a value for ${p}, which the schema does not have`);
  if (problems.length)
    throw new Error(`the fake game does not match API ${schema.version}:\n  ${problems.join("\n  ")}`);
})();

const ID = /^[a-z0-9][a-z0-9._-]*\/[a-z0-9][a-z0-9._-]*$/;
// The game's limits the fake game holds too (host/modapi/modrt_internal.h)
const LOG_LINES = 100;
const SUBSCRIPTIONS = 1024;

/** A member as the messages name it: "longshot/game flags.get()" (the C bindings' words). */
function memberName(path, suffix) {
  const dot = path.lastIndexOf(".");
  const ns = schema.namespaces.find((n) => n.name === (dot < 0 ? "longshot" : path.slice(0, dot)));
  return `${ns.module} ${ns.parent ? ns.member + "." : ""}${path.slice(dot + 1)}${suffix}`;
}

/** Link from zeros: where setPlayer starts when there was no Link. */
function zeroPlayer() {
  const p = zeroOf(schema, { kind: "record", name: "PlayerState" });
  delete p.frame;
  return p;
}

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
  // (checked before a line of the mod is read, as the game's resolver does: a mismatch is said as one, never as an
  //  import that fails to link)
  if (typeof manifest.api !== "string" || !/^\d+\.\d+$/.test(manifest.api))
    problems.push(`"api" must be the API version the mod was written for, such as "${schema.version}"`);
  else if (!apiFits(manifest.api))
    problems.push(`"api": "${manifest.api}" is not this fake game's API ${schema.version}: while the API is 0.x a `
      + "minor version may break, so the game keeps such a mod off (reason \"api\"; spec 14.1)");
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

/** Whether a mod written for API `api` runs here: the same major, and while it is 0 the same minor too. */
function apiFits(api) {
  const [major, minor] = api.split(".").map(Number);
  const [ourMajor, ourMinor] = schema.version.split(".").map(Number);
  return major === ourMajor && (major === 0 ? minor === ourMinor : minor <= ourMinor);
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

function checkSlot(what, slot) {
  if (!Number.isSafeInteger(slot) || slot < 0 || slot > 99)
    throw new Error(`${what}: a slot is a number from 0 to 99, the game's slot_00 to slot_99`);
}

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
   * @param {object} [options.storage]  the mod's stored data as an earlier game left it (storageSnapshot()): a restart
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
    this._version = { api: schema.version, longshot: "0.0.0-fake", gameBuild: "0000000000000000000000000000000000000000" };
    /** Link, or null when there is none (the title screen, loading): what player.state() gives */
    this._player = null;
    this._flags = new Map();
    this._flagKinds = new Map();
    /** Every write the mod tried: {frame, call, flag, before, value, result} (result "ok" or the error's name). */
    this.writes = [];
    /** The writes taken in this frame, made after its update listeners (_applyWrites), as the game makes them */
    this._pendingWrites = [];
    // items (docs/items.md): what Link holds, the events waiting for the next frame, and the mod's grants
    this._held = new Map();
    this._itemsQueued = { checked: [], granted: [] };
    this._itemsNow = { checked: [], granted: [] };
    /** The mod's grants, as the game's queue keeps them: {item, count, key, state: "queued"|"given"|"saved"}. */
    this._grants = [];
    this._subscribers = new Map();
    this._logWindow = { second: -1, lines: 0, dropped: 0 };
    this._faultsReported = 0;

    /** The mod's UI as the game's host would hold it: its tree, surfaces and slots, and the player's side (press,
     *  change, close...: delivered at the next frame). See lib/fake-ui.js */
    this.ui = new FakeUi(this.manifest.id);
    this._uiFlush = false;
    this._uiModules = null;
    /** The mod's declared settings (mod.json "settings"), at their defaults */
    this._settingRows = new Map();
    this._settings = new Map();
    for (const row of Array.isArray(this.manifest.settings) ? this.manifest.settings : [])
      if (row && typeof row.id === "string") {
        this._settingRows.set(row.id, row);
        this._settings.set(row.id, row.default ?? null);
      }
    this._settingChanges = [];
    this._storage = new FakeStorage(this.manifest.version, options.storage);
    /** storage.save's data became current (a slot loaded, the title screen): fires `loaded` at that next frame */
    this._loaded = null;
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

  /** Changes the game's state: {mode, map, age, timeOfDay} (its `frame` is the game's). */
  setState(partial) {
    const next = { ...this._state, ...partial };
    delete next.frame;
    const err = checkValue(schema, { kind: "record", name: "GameState" }, { ...next, frame: 0 }, "setState");
    if (err)
      throw new Error(err);
    this._state = next;
    return this;
  }

  /**
   * Changes Link: {position, velocity, life, maxLife, rupees, maxRupees}; position and velocity may be partial. Link is
   * there from then on (player.state() is not null), from zeros when he was not; setPlayer(null) takes him away.
   */
  setPlayer(partial) {
    if (partial === null) {
      this._player = null;
      return this;
    }
    const base = this._player ?? zeroPlayer();
    const next = { ...base, ...partial };
    delete next.frame;
    for (const k of ["position", "velocity"])
      if (partial[k])
        next[k] = { ...base[k], ...partial[k] };
    const err = checkValue(schema, { kind: "record", name: "PlayerState" }, { ...next, frame: 0 }, "setPlayer");
    if (err)
      throw new Error(err);
    this._player = next;
    return this;
  }

  /** Puts Link in a map: mode "play", the map, his age, and Link there. */
  enterMap(map, { age = "child", timeOfDay = 12 } = {}) {
    this.setState({ mode: "play", map, age, timeOfDay });
    return this.setPlayer({});
  }

  /** Back to the title screen: no map, no Link, and no playthrough's data in storage.save. */
  toTitle() {
    const was = this._state.mode === "title";
    this._state = { mode: "title", map: null, age: null, timeOfDay: null };
    this._player = null;
    this._storage.title();
    if (!was)
      this._dataLoaded(null);
    return this;
  }

  // ---- the save slots and storage (docs/modding/storage.md) ----

  /** storage.save's data is a slot's now (or none): `storage.save.loaded` fires at the next frame, as in the game. */
  _dataLoaded(slot) {
    this._loaded = { frame: this.frame + 1, slot };
  }

  /**
   * The game saves into a slot (default: the playthrough's own, else 0): storage.save's data as it is now is
   * committed to it, as the game commits it with its own save.
   */
  saveGame(slot = this._storage.slot ?? 0) {
    checkSlot("saveGame", slot);
    this._storage.save(slot);
    this._grantsSaved();
    return this;
  }

  /** The game loads a slot from the file select: storage.save holds that slot's committed data. */
  loadSlot(slot) {
    checkSlot("loadSlot", slot);
    this._storage.load(slot);
    this._dataLoaded(slot);
    this._grantsReloaded();
    return this;
  }

  /** The game goes back to the last save (it reads the slot's save again): changes since then are dropped. */
  reload() {
    if (this._storage.slot === null)
      throw new Error("reload: no slot is loaded (loadSlot or saveGame first)");
    this._storage.load(this._storage.slot);
    this._dataLoaded(this._storage.slot);
    this._grantsReloaded();
    return this;
  }

  /** A slot copied, as the launcher or the game's file select does: its mod data goes with it. */
  copySlot(from, to) {
    checkSlot("copySlot", from);
    checkSlot("copySlot", to);
    this._storage.copySlot(from, to);
    return this;
  }

  /** A slot deleted: its mod data goes with it. */
  deleteSlot(slot) {
    checkSlot("deleteSlot", slot);
    this._storage.deleteSlot(slot);
    return this;
  }

  /**
   * The mod's stored data as plain values: "global", "profile", or "save" (the playthrough's, uncommitted changes
   * included; with a slot, that slot's committed data, or null when it has none).
   */
  storedData(scope, slot) {
    return this._storage.read(scope, slot);
  }

  /**
   * Puts data in storage as an earlier run left it, for a migration's test: { dataVersion, modVersion } say which
   * shape and which version of the mod wrote it (a newer modVersion than the manifest's is refused: NewerDataError), and
   * { slot } which slot's for "save".
   */
  seedStorage(scope, data, options = {}) {
    this._storage.seed(scope, data, options);
    return this;
  }

  /** What the disk holds (global, profile, every slot's committed data): a later game's `storage` option. */
  storageSnapshot() {
    return this._storage.snapshot();
  }

  /**
   * Sets a flag; a flag exists in the fake game's name list once set. kind: the game's container it is in, which
   * decides whether a mod may write it (lib/schema.json's writes): "bool" (a switch), "int" (a counter, the default),
   * or "enum", "uint", "float", "text", which no mod writes.
   */
  setFlag(name, value, { kind = "int" } = {}) {
    if (typeof name !== "string" || !Number.isSafeInteger(value))
      throw new Error("setFlag(name, value): a name and a whole number (a switch is 0 or 1)");
    if (!FLAG_KINDS.includes(kind))
      throw new Error(`setFlag: kind must be one of ${FLAG_KINDS.join(", ")}`);
    this._flags.set(name, value);
    this._flagKinds.set(name, kind);
    return this;
  }

  /**
   * Changes one of the mod's declared settings as the player does in its page of the Mods tab: the mod's useSetting
   * hooks see it at the next frame.
   */
  setSetting(id, value) {
    const err = this._checkSetting(id, value);
    if (err)
      throw new Error(`setSetting: ${err.message}`);
    this._settings.set(id, value);
    this._settingChanges.push(id);
    return this;
  }

  /** A declared setting's value now. */
  setting(id) {
    if (!this._settingRows.has(id))
      throw new Error(`setting: mod.json declares no setting "${id}"`);
    return this._settings.get(id);
  }

  _checkSetting(id, value) {
    const row = this._settingRows.get(id);
    if (!row)
      return new ApiError("UnknownNameError", `no setting "${id}" in mod.json's "settings"`, { list: "settings", value: id });
    const t = row.type;
    const ok = t === "toggle" ? typeof value === "boolean"
      : t === "choice" ? Number.isInteger(value) && value >= 0 && value < (row.options ?? []).length
      : t === "slider" || t === "number" ? typeof value === "number" && Number.isFinite(value)
        && (row.min === undefined || value >= row.min) && (row.max === undefined || value <= row.max)
      : typeof value === "string";
    return ok ? null : new ApiError("ArgumentError", `the setting "${id}" (${t}) cannot be ${JSON.stringify(value)}`);
  }

  /** A flag's value as the game holds it now (after the mod's writes), or undefined when there is no such flag. */
  flag(name) {
    return this._flagExists(name) ? this._flagValue(name) : undefined;
  }

  // ---- items: what the game does, scripted (each reported to the mod at the next frame, as the game's are) ----

  /**
   * Link checks a place: a chest opened, a heart taken. `id` is its placement id, 16 hex digits; the map is the current
   * one unless given. `resets`: the game sets it back by itself later (a pot, an enemy).
   */
  checkPlace(id, { map = this._state.map ?? "", resets = false } = {}) {
    if (typeof id !== "string" || !/^[0-9a-f]{16}$/.test(id))
      throw new Error("checkPlace(id): the placement id as 16 lower-case hex digits");
    this._itemsQueued.checked.push({ location: `${map}/${id}`, map, id, resets: Boolean(resets) });
    return this;
  }

  /** An item reaches Link's inventory by the game's doing: a chest's, a drop, a shop (reason "buy")... */
  takeItem(item, count = 1, reason = "pickUp") {
    itemName(item);
    if (!Number.isSafeInteger(count) || count < 1)
      throw new Error("takeItem(item, count): count is a whole number of 1 or more");
    this._held.set(item, (this._held.get(item) ?? 0) + count);
    this._itemsQueued.granted.push({ item, count, reason, mod: null, key: null });
    return this;
  }

  /** How many of an item Link holds, set without any event (a save's inventory). */
  setHeld(item, count) {
    itemName(item);
    this._held.set(item, count);
    return this;
  }

  /** The Longshot release and the game build `version` reports: {longshot, gameBuild}. Before start(): it is fixed
   *  for the session once the mod runs. */
  setVersion(partial) {
    if (this.started)
      throw new Error("setVersion: before start(), as `version` is the same for the whole session");
    this._version = { ...this._version, ...partial, api: schema.version };
    const err = checkValue(schema, { kind: "record", name: "Version" }, this._version, "setVersion");
    if (err)
      throw new Error(err);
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
    // The API's modules: one SyntheticModule per specifier, its exports the frozen object's members and `default`
    const apiModules = new Map();
    const apiModule = (specifier) => {
      const m = MODULES.get(specifier);
      if (!m)
        throw new Error(`import "${specifier}": API ${schema.version} has no such module (it has `
          + `${schema.modules.filter((x) => !x.reserved).map((x) => JSON.stringify(x.name)).join(", ")})`);
      if (m.reserved)
        throw new Error(`import "${specifier}": reserved for a later API version; API ${schema.version} does not have it`);
      if (!apiModules.has(specifier)) {
        const obj = m.js ? this._jsModules()[specifier] : this._realm.modules[specifier];
        const names = Object.keys(obj);
        apiModules.set(specifier, new vm.SyntheticModule([...names, "default"], function init() {
          for (const name of names)
            this.setExport(name, obj[name]);
          this.setExport("default", obj);
        }, { context, identifier: `longshot:${specifier}` }));
      }
      return apiModules.get(specifier);
    };
    const typescript = isTypeScriptMod(this.modDir);
    const load = (file) => {
      if (!modules.has(file)) {
        let source;
        try {
          source = isTypeScript(file) ? compileFile(file, this.modDir) : fs.readFileSync(file, "utf8");
        } catch (err) {
          throw this._hostError(err, "while compiling the mod");
        }
        modules.set(file, new vm.SourceTextModule(source, { context, identifier: pathToFileURL(file).href }));
      }
      return modules.get(file);
    };
    const linker = async (specifier, referencing) => {
      if (specifier === "longshot" || specifier.startsWith("longshot/"))
        return apiModule(specifier);
      if (specifier.startsWith("mod:"))
        throw new Error(`import "${specifier}": other mods are not in the fake game yet`);
      if (!specifier.startsWith("./") && !specifier.startsWith("../"))
        throw new Error(`import "${specifier}" in ${referencing.identifier}: a mod imports the API's modules `
          + `("longshot/game"), its own files by relative path ("./x.js"), and nothing else (spec 7.2). Bundle npm `
          + "packages first");
      const from = path.dirname(fileURLToPath(referencing.identifier));
      if (/\.m?ts$/.test(specifier))
        throw new Error(`import "${specifier}" in ${referencing.identifier}: name the built file (`
          + `${specifier.replace(/ts$/, "js")}), which is what the game finds`);
      const target = path.join(from, specifier);
      return load(inside(this.modDir, typescript ? resolveSourceImport(target) ?? target : target));
    };
    let entryFile = path.join(this.modDir, this.manifest.entry);
    if (typescript) {
      const source = sourceOfBuilt(this.modDir, entryFile);
      if (!source)
        throw new Error(`mod.json's "entry" is "${this.manifest.entry}", which no source in src/ builds: a TypeScript `
          + "mod's entry is the built file, \"dist/main.js\" for src/main.ts");
      entryFile = source;   // (its source, not a dist/ that may be stale)
    }
    const entry = load(inside(this.modDir, entryFile));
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
   * Steps game frames. Each fires the phases' events in their order (for API 0.1: `frame`, `storage.save.loaded` when
   * a slot's data became current, then `update`, at the main thread's window acquire), lets the mod's promises settle,
   * then makes the frame's writes (game.flags.set, player.set), as the game makes them after update.
   */
  async frames(count = 1, { dt } = {}) {
    await this.start();
    const order = schema.phases.flatMap((phase) => [...EVENTS.values()]
      .filter((e) => e.phase === phase.name).sort((a, b) => a.order - b.order));
    for (let i = 0; i < count && !this.stopped; i++) {
      this.frame += 1;
      this.lastDt = dt ?? this.dt;
      this.time += this.lastDt;
      this._logTick();
      // (the settings the player changed, then the UI's events of the last frame: before the frame event, as in the game)
      for (const id of this._settingChanges.splice(0))
        this._realmCall("ui:setting", id, "longshot/ui settings");
      const uiEvents = this.ui._take();
      if (uiEvents.length)
        this._realmCall("ui:events", uiEvents, "longshot/ui events");
      this._itemsNow = this._itemsQueued;  // (what the game did since the last frame's serial point)
      this._itemsQueued = { checked: [], granted: [] };
      for (const e of order) {
        if (this.stopped || !this._subscribers.get(e.path))
          continue;  // (an event builds no payload when nothing listens)
        if ((e.permission !== "none" && !this.granted.has(e.permission)) || !this.hasFeature(e.feature))
          continue;  // (revoked, or the build lacks it: nothing more is delivered)
        const made = eventPayloads[e.path](this);
        if (made === undefined)
          continue;  // (it did not happen in this frame: storage.save.loaded)
        for (const payload of Array.isArray(made) ? made : [made]) {  // (items' events: one each, in turn)
          if (this.stopped)
            break;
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
      }
      // (the reconciler's batch: once, at the end of the update round, when it asked for one)
      if (this._uiFlush && !this.stopped) {
        this._uiFlush = false;
        this._realmCall("ui:flush", null, "longshot/ui flush");
      }
      this._giveOne();
      await tick();
      this._applyWrites();   // (after every listener and its promise jobs, as the game makes them after update)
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

  // longshot/ui and its jsx-runtime: the reconciler evaluated in the mod's realm, once, as the game does at the first import
  _jsModules() {
    if (!this._uiModules) {
      const factory = new vm.Script(fs.readFileSync(UI_RUNTIME, "utf8"), { filename: UI_RUNTIME })
        .runInContext(this._context);
      this._uiModules = this._realm.uiModules(factory);
    }
    return this._uiModules;
  }

  // Calls one of longshot/ui's functions in the realm (as the host does, under a time limit); a throw is a fault
  _realmCall(path, payload, where) {
    let faults;
    try {
      faults = JSON.parse(new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}](${JSON.stringify(path)}, ${JSON.stringify(JSON.stringify(payload))})`,
      ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
    } catch (err) {
      faults = [{ name: "Timeout", message: `${where} ran over ${RUN_LIMIT_MS} ms (${err.message})`, stack: "" }];
    }
    for (const fault of faults)
      this._fault(where, fault);
  }

  // A flag exists once set, and Link's flags (PLAYER_FLAGS) while he is there, as the game's are in a map
  _flagExists(name) {
    return this._flags.has(name) || (PLAYER_FLAGS.has(name) && this._player !== null);
  }

  _flagValue(name) {
    return this._flags.has(name) ? this._flags.get(name) : this._player[PLAYER_FLAGS.get(name)];
  }

  _flagKind(name) {
    return this._flagKinds.get(name) ?? "int";
  }

  // The frame's taken writes, in the order they were asked for (a later one of the same flag wins)
  _applyWrites() {
    const writes = this._pendingWrites;
    this._pendingWrites = [];
    for (const w of writes)
      this._writeFlag(w.name, w.value);
  }

  // (a write that passed the checks: the flag, and Link's field when it is one)
  _writeFlag(name, value) {
    if (this._flags.has(name))
      this._flags.set(name, value);
    if (PLAYER_FLAGS.has(name) && this._player !== null)
      this._player = { ...this._player, [PLAYER_FLAGS.get(name)]: value };
  }

  _bridge(op, a, b) {
    try {
      if (op === "call")
        return JSON.stringify({ value: this._call(a, JSON.parse(b)) ?? null });
      if (op === "frame")
        return JSON.stringify({ value: this.frame });
      if (op === "constant") {
        const value = constantValues[a](this);
        const c = CONSTANTS.get(a);
        const err = checkValue(schema, c.type, value, `the constant ${a}`);
        if (err)
          throw new Error(`fake game: ${err}`);
        return JSON.stringify({ value });
      }
      if (op === "enter") {
        const f = FUNCTIONS.get(a);
        this._enter(memberName(a, "()"), f.permission, f.feature, f.contexts);
        return "null";
      }
      if (op === "enterEvent") {
        const e = EVENTS.get(a);
        this._enter(memberName(a, ".on()"), e.permission, e.feature, ["mod"]);
        return "null";
      }
      if (op === "subscribe") {
        const live = [...this._subscribers.values()].reduce((sum, n) => sum + n, 0);
        if (live >= SUBSCRIPTIONS)
          throw new ApiError("LimitError", `${memberName(a, ".on()")}: a mod may have ${SUBSCRIPTIONS} subscriptions at once`);
        this._subscribers.set(a, (this._subscribers.get(a) ?? 0) + 1);
        return "null";
      }
      if (op === "unsubscribe") {
        this._subscribers.set(a, Math.max(0, (this._subscribers.get(a) ?? 0) - 1));
        return "null";
      }
      if (op === "uiCommit") {
        if (this.stopped)
          return JSON.stringify({ value: false });
        const why = this.ui.apply(a);
        if (why)   // (refused whole: a fault, as in the game; the reconciler is told false and sends its trees again)
          this._fault("longshot/ui commit", { name: "Refused", message: why, stack: "" });
        return JSON.stringify({ value: !why });
      }
      if (op === "uiRequestFlush") {
        this._uiFlush = true;
        return "null";
      }
      if (op === "settingGet") {
        if (!this._settingRows.has(a))
          throw this._checkSetting(a, null);
        return JSON.stringify({ value: this._settings.get(a) });
      }
      if (op === "settingSet") {
        const value = JSON.parse(b);
        const err = this._checkSetting(a, value);
        if (err)
          throw err;
        this._settings.set(a, value);
        return "null";
      }
      if (op === "fault") {
        this._fault(a, JSON.parse(b));
        return "null";
      }
      throw new Error(`unknown bridge operation ${op}`);
    } catch (err) {
      if (err instanceof ApiError)
        return JSON.stringify({ error: { name: err.name, message: err.message, fields: err.fields } });
      // (the fake's own checks of what it returns: in the game this is HostError, a Longshot bug)
      return JSON.stringify({ error: { name: "HostError", message: `fake game: ${err.stack}` } });
    }
  }

  _enter(what, permission, feature, contexts) {
    if (this.stopped)
      throw new ApiError("ContextError", `${what}: the mod is stopped`);
    if (!contexts.includes("mod"))
      throw new ApiError("ContextError", `${what} cannot be called from the mod's own script`);
    if (permission !== "none" && !this.granted.has(permission))
      throw new ApiError("PermissionError",
        `${what} needs the permission "${permission}": add it to mod.json's "permissions"`, { permission });
    if (feature && !this.hasFeature(feature))
      throw new ApiError("NotAvailableError", `${what}: this game build has no "${feature}" (has() says false)`,
        { feature });
  }

  _call(fnPath, args) {
    const f = FUNCTIONS.get(fnPath);
    this._enter(memberName(fnPath, "()"), f.permission, f.feature, f.contexts);
    let value = services[fnPath](this, ...args);
    if (!f.returns)
      return undefined;
    value = this._withoutMissing(f.returns, value);
    const err = checkValue(schema, f.returns, value, `${memberName(fnPath, "()")}'s result`);
    if (err)
      throw new Error(`fake game: ${err}`);
    return value;
  }

  // A field whose feature this build lacks reads null, never a made-up 0 (types.toml's records).
  _withoutMissing(type, value) {
    const t = type.kind === "optional" ? type.of : type;
    if (t.kind !== "record" || value === null || value === undefined)
      return value;
    const out = { ...value };
    for (const f of RECORDS.get(t.name).fields) {
      if (f.feature && !this.hasFeature(f.feature))
        out[f.name] = null;
      else
        out[f.name] = this._withoutMissing(f.type, out[f.name]);
    }
    return out;
  }

  // items.grant(item, { count, key }) (host/modapi/items.c): queued, or known when a grant with the key was made before
  _grantItem(item, { count = 1, key } = {}) {
    itemName(item);
    if (count < 1 || count > 999)
      throw new ApiError("ArgumentError", `count: 1 to 999, not ${count}`);
    if (key !== undefined && (key === "" || new TextEncoder().encode(key).length > 200 || key.includes("\0")))
      throw new ApiError("ArgumentError", "key: 1 to 200 bytes, without a NUL (leave it out for none)");
    if (key !== undefined && this._grants.some((g) => g.key === key))
      return "known";
    this._grants.push({ item, count, key: key ?? null, state: "queued" });
    return "queued";
  }

  // The game saved (saveGame): the grants given so far are in the save; one with a key is kept, so its key stays known
  _grantsSaved() {
    this._grants = this._grants.filter((g) => g.state !== "given" || g.key !== null);
    for (const g of this._grants)
      if (g.state === "given")
        g.state = "saved";
  }

  // A save was loaded (loadSlot, reload): the grants given since the last save are not in it, so they wait again
  _grantsReloaded() {
    for (const g of this._grants)
      if (g.state === "given") {
        g.state = "queued";
        this._held.set(g.item, Math.max(0, (this._held.get(g.item) ?? 0) - g.count));
      }
  }

  // One queued grant given a frame, after the frame's events, while Link is in play and the mod holds items.grant; the
  // add is reported at the next frame, as the game's own adds are
  _giveOne() {
    if (this.stopped || this._state.mode !== "play" || !this.granted.has("items.grant") || !this.hasFeature("items.grant"))
      return;
    const g = this._grants.find((x) => x.state === "queued");
    if (!g)
      return;
    g.state = "given";
    this._held.set(g.item, (this._held.get(g.item) ?? 0) + g.count);
    this._itemsQueued.granted.push({ item: g.item, count: g.count, reason: g.item.startsWith("Item_Melody_") ? "learned"
      : "script", mod: this.manifest.id, key: g.key });
  }

  // The log's second (of fake time): when it has passed, the lines dropped in it are told, once.
  _logTick() {
    const second = Math.floor(this.time);
    if (this._logWindow.second === second)
      return;
    if (this._logWindow.dropped)
      this._pushLog("warn", `${this._logWindow.dropped} log lines dropped (more than ${LOG_LINES} in a second)`);
    this._logWindow = { second, lines: 0, dropped: 0 };
  }

  // Never throws: past 100 lines a second they are dropped and counted (spec 12.6), as in the game.
  _log(level, parts) {
    this._logTick();
    if (++this._logWindow.lines > LOG_LINES) {
      this._logWindow.dropped++;
      return;
    }
    this._pushLog(level, parts.join(" "));
  }

  _pushLog(level, text) {
    const line = { level, text, frame: this.frame };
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
