// The fake game's storage (the module "longshot/storage", Modding API spec 9.5 and 9.6: three scopes, each a Store): the reference for what
// host/modapi/storage.c does in the game, with no disk. lib/services.js's storage fakes call it, and lib/fake-game.js
// gives a test the moments the game makes: a save, a load, a reload, a slot copied or deleted, the title screen.
//
// Each scope keeps its values as JSON text, as the game does, so sizes count the same: each key's UTF-8 bytes and its
// value's JSON text, added up. docs/modding/storage.md is the guide; the limits below are storage.c's.

import { ApiError } from "./services.js";

/** The limits, as host/modapi/storage.c has them (MODSTORE_*). tests/test_modstore.py holds the two together. */
export const STORAGE_LIMITS = Object.freeze({
  keyBytes: 256,
  keys: 8192,
  global: 16 * 1024 * 1024,
  profile: 4 * 1024 * 1024,
  save: 4 * 1024 * 1024,
  saveFlags: 256,   // (mod.json's saveFlags: host/mod_manifest.h MOD_SAVE_FLAGS_MAX)
});

const DATA_VERSION_MAX = 2147483647;

/** UTF-8 bytes of a well-formed string. */
export function utf8Bytes(s) {
  let n = 0;
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i);
    if (c < 0x80)
      n += 1;
    else if (c < 0x800)
      n += 2;
    else if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.length) {
      n += 4;
      i++;
    } else
      n += 3;
  }
  return n;
}

/** "1.2.3" against "1.10.0": -1, 0 or 1, by numbers; a version that is not one sorts first. */
function compareVersions(a, b) {
  const pa = String(a).split(/[.+-]/).slice(0, 3).map((x) => Number.parseInt(x, 10) || 0);
  const pb = String(b).split(/[.+-]/).slice(0, 3).map((x) => Number.parseInt(x, 10) || 0);
  for (let i = 0; i < 3; i++)
    if ((pa[i] ?? 0) !== (pb[i] ?? 0))
      return (pa[i] ?? 0) < (pb[i] ?? 0) ? -1 : 1;
  return 0;
}

/** The key of storage.save's data the mod's save flags are kept under (host/modapi/storage.c FLAGS_KEY): the empty key,
 *  which no mod's key can be (a key is 1 to 256 bytes), so keys() never lists it and get() never reads it */
export const FLAGS_KEY = "";
const FLAG_ID = /^[A-Za-z0-9._-]{1,64}$/;
const INT32 = [-2147483648, 2147483647];

/**
 * mod.json's "saveFlags" read as host/mod_manifest.c reads it (read_save_flags): { flags: Map(id -> {id, kind, min, max,
 * def}), problem } with problem a string naming what is refused (the game refuses the whole manifest then), else null.
 */
export function readSaveFlags(list, permissions = []) {
  const flags = new Map();
  if (list === undefined)
    return { flags, problem: null };
  const bad = (why) => ({ flags: new Map(), problem: "saveFlags: " + why });
  if (!Array.isArray(list))
    return bad("not an array");
  if (list.length > STORAGE_LIMITS.saveFlags)
    return bad(`more than ${STORAGE_LIMITS.saveFlags} flags`);
  const whole = (v, lo, hi) => typeof v === "number" && Number.isInteger(v) && v >= lo && v <= hi;
  for (const x of list) {
    if (x === null || typeof x !== "object" || Array.isArray(x))
      return bad("an entry that is not an object");
    if (typeof x.id !== "string")
      return bad('a flag without an "id" (a string)');
    if (!FLAG_ID.test(x.id))
      return bad(`"${x.id.slice(0, 80)}" is not a flag's id (1 to 64 of letters, digits, . _ -)`);
    if (x.kind !== "switch" && x.kind !== "counter")
      return bad(`"${x.id}": "kind" is "switch" or "counter"`);
    if (x.kind === "switch" && (x.min !== undefined || x.max !== undefined))
      return bad(`"${x.id}": a switch has no "min" or "max" (it is 0 or 1)`);
    if ((x.min !== undefined && !whole(x.min, ...INT32)) || (x.max !== undefined && !whole(x.max, ...INT32)))
      return bad(`"${x.id}": "min" and "max" are whole numbers of 32 bits`);
    const min = x.kind === "switch" ? 0 : x.min ?? 0, max = x.kind === "switch" ? 1 : x.max ?? INT32[1];
    if (min > max)
      return bad(`"${x.id}": "min" is more than "max"`);
    if (x.default !== undefined && !whole(x.default, min, max))
      return bad(`"${x.id}": its default is a whole number from ${min} to ${max}`);
    if (flags.has(x.id))
      return bad(`the id "${x.id}" twice`);
    flags.set(x.id, { id: x.id, kind: x.kind, min, max, def: x.default ?? (min > 0 ? min : max < 0 ? max : 0) });
  }
  if (flags.size && !permissions.includes("storage"))
    return bad('save flags need "storage" in "permissions" (they are kept in storage.save)');
  return { flags, problem: null };
}

/** One scope's data: keys to JSON text, the data's version number, the mod version that last wrote it. */
class Scope {
  constructor(name, data = new Map(), dataVersion = 0, modVersion = null) {
    this.name = name;
    this.data = data;
    this.dataVersion = dataVersion;
    this.modVersion = modVersion;
  }

  clone() {
    return new Scope(this.name, new Map(this.data), this.dataVersion, this.modVersion);
  }

  used() {
    let n = 0;
    for (const [k, v] of this.data)
      n += utf8Bytes(k) + utf8Bytes(v);
    return n;
  }

  toJSON() {
    return { dataVersion: this.dataVersion, modVersion: this.modVersion, data: Object.fromEntries(this.data) };
  }

  static from(name, o) {
    if (!o)
      return new Scope(name);
    return new Scope(name, new Map(Object.entries(o.data ?? {})), o.dataVersion ?? 0, o.modVersion ?? null);
  }
}

export class FakeStorage {
  /**
   * @param {string} modVersion  the running mod's version (its manifest's)
   * @param {object} [snapshot]  what storageSnapshot() returned: the disk as a previous run left it
   */
  constructor(modVersion, snapshot) {
    this.modVersion = String(modVersion ?? "0.0.0");
    this.global = Scope.from("global", snapshot?.global);
    this.profile = Scope.from("profile", snapshot?.profile);
    /** @type {Map<number, Scope>} the slots' committed data, as on the disk */
    this.slots = new Map(Object.entries(snapshot?.slots ?? {}).map(([n, o]) => [Number(n), Scope.from("save", o)]));
    /** the working data of the playthrough: what storage.save reads and changes */
    this.work = new Scope("save");
    /** @type {number | null} */
    this.slot = null;
  }

  // ---- what the API's fakes call ----

  scope(name) {
    return name === "save" ? this.work : this[name];
  }

  enter(name) {
    const s = this.scope(name);
    if (s.modVersion !== null && compareVersions(s.modVersion, this.modVersion) > 0)
      throw new ApiError("NewerDataError", `storage.${name}: its data was written by version ${s.modVersion} of this `
        + `mod, newer than the ${this.modVersion} running: it is kept as it is and not read (update the mod)`,
        { scope: name, version: String(s.modVersion) });
    return s;
  }

  static checkKey(name, key) {
    const n = utf8Bytes(key);
    if (n < 1 || n > STORAGE_LIMITS.keyBytes)
      throw new ApiError("ArgumentError", `storage.${name}: a key is 1 to ${STORAGE_LIMITS.keyBytes} bytes of text `
        + `(this one is ${n})`);
  }

  get(name, key) {
    const s = this.enter(name);
    FakeStorage.checkKey(name, key);
    const text = s.data.get(key);
    return text === undefined ? null : JSON.parse(text);
  }

  has(name, key) {
    const s = this.enter(name);
    FakeStorage.checkKey(name, key);
    return s.data.has(key);
  }

  set(name, key, value) {
    const s = this.enter(name);
    FakeStorage.checkKey(name, key);
    if (value === null)
      return this.remove(name, key);
    const text = JSON.stringify(value);
    const old = s.data.get(key);
    if (old === undefined && s.data.size >= STORAGE_LIMITS.keys)
      throw new ApiError("QuotaError", `storage.${name}: a scope holds at most ${STORAGE_LIMITS.keys} keys; nothing was `
        + "changed", { scope: name });
    const after = s.used() - (old === undefined ? 0 : utf8Bytes(key) + utf8Bytes(old)) + utf8Bytes(key) + utf8Bytes(text);
    if (after > STORAGE_LIMITS[name] && after > s.used())
      throw new ApiError("QuotaError", `storage.${name}: ${after} bytes would pass its quota of `
        + `${STORAGE_LIMITS[name]} (spec 12.6); nothing was changed`, { scope: name });
    s.data.set(key, text);
    s.modVersion = this.modVersion;
  }

  remove(name, key) {
    const s = this.enter(name);
    FakeStorage.checkKey(name, key);
    if (s.data.delete(key))
      s.modVersion = this.modVersion;
  }

  keys(name) {
    // (byte order of the UTF-8 text, as the game sorts them: by code point, which is the same order; never the flags')
    return [...this.enter(name).data.keys()].filter((k) => k !== FLAGS_KEY).sort((a, b) => {
      const x = [...a], y = [...b];
      for (let i = 0; i < Math.min(x.length, y.length); i++)
        if (x[i] !== y[i])
          return x[i].codePointAt(0) - y[i].codePointAt(0);
      return x.length - y.length;
    });
  }

  usedBytes(name) {
    return this.enter(name).used();
  }

  dataVersion(name) {
    return this.enter(name).dataVersion;
  }

  setDataVersion(name, version) {
    const s = this.enter(name);
    if (version < 0 || version > DATA_VERSION_MAX)
      throw new ApiError("ArgumentError", `storage.${name}.setDataVersion: the version is from 0 to ${DATA_VERSION_MAX}`);
    s.dataVersion = version;
    s.modVersion = this.modVersion;
  }

  // ---- storage.save.flags: the declared flags (readSaveFlags) in the save scope's entry FLAGS_KEY ----

  /** The declared flags this store checks names against (lib/fake-game.js gives them from mod.json) */
  declareFlags(flags) {
    this.flagDecl = flags;
  }

  flag(name) {
    const f = this.flagDecl?.get(name);
    if (!f)
      throw new ApiError("UnknownNameError", `storage.save.flags: no flag named ${JSON.stringify(name)} in mod.json's `
        + '"saveFlags"', { list: "saveFlags", value: name });
    return f;
  }

  flagGet(name) {
    const s = this.enter("save");
    const f = this.flag(name);
    const all = s.data.has(FLAGS_KEY) ? JSON.parse(s.data.get(FLAGS_KEY)) : {};
    return Number.isInteger(all[name]) && all[name] >= f.min && all[name] <= f.max ? all[name] : f.def;
  }

  flagSet(name, value) {
    const s = this.enter("save");
    const f = this.flag(name);
    if (!Number.isInteger(value) || value < f.min || value > f.max)
      throw new ApiError("ArgumentError", `storage.save.flags.set(): "${name}" is a ${f.kind}, from ${f.min} to ${f.max}; `
        + `${value} is refused and nothing was changed`);
    const all = s.data.has(FLAGS_KEY) ? JSON.parse(s.data.get(FLAGS_KEY)) : {};
    all[name] = value;
    const sorted = Object.fromEntries(Object.keys(all).sort().map((k) => [k, all[k]]));
    const text = JSON.stringify(sorted);
    const old = s.data.get(FLAGS_KEY);
    const after = s.used() - (old === undefined ? 0 : utf8Bytes(old)) + utf8Bytes(text);
    if (after > STORAGE_LIMITS.save && after > s.used())
      throw new ApiError("QuotaError", `storage.save: ${after} bytes would pass its quota of ${STORAGE_LIMITS.save} `
        + "(spec 12.6); nothing was changed", { scope: "save" });
    s.data.set(FLAGS_KEY, text);
    s.modVersion = this.modVersion;
  }

  flagNames() {
    return [...(this.flagDecl?.keys() ?? [])];
  }

  /** The flags as stored (a test's look): the playthrough's, or a slot's committed ones; {} when none was set */
  readFlags(slot) {
    const s = slot === undefined ? this.work : this.slots.get(slot);
    return s?.data.has(FLAGS_KEY) ? JSON.parse(s.data.get(FLAGS_KEY)) : {};
  }

  // ---- the game's moments (lib/fake-game.js's test helpers) ----

  /** The game saves into a slot: the working data is committed to it, and it is the playthrough's slot now. */
  save(slot) {
    // (data the running version may not read stays as it is, in the slot it was read from: the game keeps the newer
    // version's file there; saved to another slot, that slot keeps none of this mod's data, as the game removes its
    // file. Data this mod never touched is saved empty, which leaves no other playthrough's there either)
    if (this.work.modVersion === null || compareVersions(this.work.modVersion, this.modVersion) <= 0)
      this.slots.set(slot, this.work.clone());
    else if (slot !== this.slot)
      this.slots.delete(slot);
    this.slot = slot;
  }

  /** The game reads a slot's save: the playthrough's data is that slot's, as committed; changes since are dropped. */
  load(slot) {
    this.work = (this.slots.get(slot) ?? new Scope("save")).clone();
    this.slot = slot;
  }

  /** The title screen: no playthrough, no data. */
  title() {
    this.work = new Scope("save");
    this.slot = null;
  }

  copySlot(from, to) {
    if (this.slots.has(from))
      this.slots.set(to, this.slots.get(from).clone());
    else
      this.slots.delete(to);
  }

  deleteSlot(slot) {
    this.slots.delete(slot);
    if (this.slot === slot)
      this.slot = null;
  }

  // ---- seeing and seeding it ----

  /** The data as plain values: a scope's, a slot's committed one (save with a slot), or the playthrough's (save). */
  read(name, slot) {
    const s = name === "save" ? (slot === undefined ? this.work : this.slots.get(slot)) : this[name];
    if (!s)
      return null;
    return Object.fromEntries([...s.data].filter(([k]) => k !== FLAGS_KEY).map(([k, v]) => [k, JSON.parse(v)]));
  }

  /** Puts data in a scope as if a run of the mod had left it (for a migration's test): a slot's for save. */
  seed(name, data, { dataVersion = 0, modVersion = this.modVersion, slot } = {}) {
    const s = new Scope(name, new Map(Object.entries(data).map(([k, v]) => [k, JSON.stringify(v)])), dataVersion,
      modVersion);
    if (name === "save") {
      if (slot === undefined)
        throw new Error("seedStorage(\"save\", ...): name the slot ({ slot: 0 }); loadSlot(0) then reads it");
      this.slots.set(slot, s);
    } else if (name === "global" || name === "profile") {
      this[name] = s;
    } else {
      throw new Error(`seedStorage: no scope ${JSON.stringify(name)} (global, profile, save)`);
    }
  }

  /** What would be on the disk: the global and profile data and every slot's committed data, not the playthrough's. */
  snapshot() {
    return JSON.parse(JSON.stringify({
      global: this.global, profile: this.profile, slots: Object.fromEntries(this.slots),
    }));
  }
}
