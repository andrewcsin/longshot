// The content stage in the fake game (Modding API spec 6.2): a mod's content module (mod.json's "content") run once in a
// realm of its own, context "content" (only "longshot", "longshot/log", "longshot/content" and the mod's own files), and
// what it declares made into the same files the game makes of it: host/mod_content.c's rules, written again here. The
// two are held to each other by tests/mod_vectors/content.json (tests/test_mod_content.py runs both).
//
// What a test sees: game.content (after start): { names: {id: game name}, results: [...], plan, outputs: {path: text},
// problems: [...] }. `outputs` are the files the game would serve as the mod's (patches/*.json, packs/*.txt and their
// component patches; a model's or texture's file as {from: its path in the mod}). `problems` are what would not apply
// against the fake RomFS the test gave (new FakeGame({ romfs })): an actor copied that it has no pack of, a map it has not.
//
// Nothing here comes from the game: the fake RomFS is the test's (its default names no real file version).

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath, pathToFileURL } from "node:url";
import { ApiError, services } from "./services.js";
import { compileFile, isTypeScript, isTypeScriptMod, loadCompiler, resolveSourceImport } from "./compile.js";
import { importKind } from "./fake-files.js";
import { jsonModule } from "./json-module.js";

// (content.change's file: a map's file of placements, as the host's reader names it)
const CHANGE_FILE = /^Banc\/[A-Za-z0-9_]{1,63}\/[A-Za-z0-9_]{1,63}_(Dynamic|Static)\.bcett\.byml\.zs$/;
export const CONTENT_MODULES = new Set(["longshot", "longshot/log", "longshot/content", "longshot/settings", "longshot/files"]);
const ID_MAX = 24;
const NAME_MAX = 64;
const DECLS_MAX = 1024;
const DEF_MAX = 65536;
const TABLES = ["ActorInfo", "GameActorInfo", "PouchActorInfo"];
const FLAG_KINDS = ["bool", "int", "float", "uint", "enum", "string"];
const GAME_NAME = /^[A-Za-z0-9_]{1,63}$/;
const ID = /^[A-Za-z][A-Za-z0-9]*$/;
const TEXTURE_NAME = /^(?![0-9]+$)[A-Za-z0-9_.-]{1,127}$/;   // (not digits alone: an object's keys keep their order)
/** a skin's texture's encoding: its "format", "auto" when it has none */
const skinFormat = (v) => (isObject(v) && v.format !== undefined ? v.format : "auto");
/** an animation's file: a string, or { file, order }'s */
const animFile = (a) => (typeof a === "string" ? a : isObject(a) ? a.file : undefined);
/** a model's texture's file: a string, or { file, format, srgb }'s */
const modelTextureFile = (t) => (typeof t === "string" ? t : isObject(t) ? t.file : undefined);
/** the texture a model's texture file is: its file name without .bntx.zs or .png */
const textureNameOf = (f) => f.split("/").at(-1).replace(/\.bntx\.zs$|\.png$/, "");
/** a skin's texture's image: its value, or its "file" */
const skinFile = (v) => (typeof v === "string" ? v : v.file);

/** The fake RomFS a test gives: the files the outputs name, and the actors and maps that would take them. */
export const DEFAULT_ROMFS = {
  mals: ["Mals/USen.Product.100.sarc.zs"],
  tables: { ActorInfo: "RSDB/ActorInfo.Product.100.rstbl.byml.zs", GameActorInfo: "RSDB/GameActorInfo.Product.100.rstbl.byml.zs",
    PouchActorInfo: "RSDB/PouchActorInfo.Product.100.rstbl.byml.zs" },
  flags: "GameData/GameDataList.Product.100.byml.zs",   // (the flag list; null: the game has none)
  actors: null,   // (null: every actor copied is taken to have a pack; a list: only those)
  maps: null,     // (null: every map; a list of map files, "Banc/<map>/<map>_Child_Dynamic.bcett.byml.zs")
};

// ---- names (mod_content.c's) ----
const enc = new TextEncoder();
/** The hash the game names a flag by: MurmurHash3 x86 32, seed 0, of its name's UTF-8 (host/mod_patch.c's). */
export function flagHash(name) {
  const b = enc.encode(name);
  let h = 0, k, i = 0;
  const mix = (x) => Math.imul((x << 15) | (x >>> 17), 0x1b873593);
  for (; i + 4 <= b.length; i += 4) {
    k = Math.imul(b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24), 0xcc9e2d51);
    h ^= mix(k);
    h = (Math.imul((h << 13) | (h >>> 19), 5) + 0xe6546b64) | 0;
  }
  k = 0;
  const left = b.length & 3;
  if (left === 3) k ^= b[i + 2] << 16;
  if (left >= 2) k ^= b[i + 1] << 8;
  if (left >= 1) {
    k ^= b[i];
    h ^= mix(Math.imul(k, 0xcc9e2d51));
  }
  h ^= b.length;
  h ^= h >>> 16;
  h = Math.imul(h, 0x85ebca6b);
  h ^= h >>> 13;
  h = Math.imul(h, 0xc2b2ae35);
  h ^= h >>> 16;
  return h >>> 0;
}
function fnv32(s) {
  let h = 0x811c9dc5;
  for (const b of enc.encode(s))
    h = Math.imul(h ^ b, 0x01000193) >>> 0;
  return h >>> 0;
}
function fnv64Part(h, s) {
  for (const b of [...enc.encode(s), 0])
    h = ((h ^ BigInt(b)) * 0x100000001b3n) & 0xffffffffffffffffn;
  return h;
}
/** A mod's word: "M" and 8 hex digits, the FNV-1a 32 of its id. */
export const wordOf = (modId) => "M" + fnv32(modId).toString(16).padStart(8, "0");
/** A placement's id: FNV-1a 64 of "longshot content place", the mod's id, the map's file and the id (each with a NUL). */
export function placeHash(modId, file, id) {
  let h = fnv64Part(0xcbf29ce484222325n, "longshot content place");
  h = fnv64Part(fnv64Part(fnv64Part(h, modId), file), id);
  return "0x" + h.toString(16).padStart(16, "0");
}
function srtHash(values) {   // (FNV-1a 32 over the floats' bytes: the game's own rule is not known)
  const f = new Float32Array(values);
  let h = 0x811c9dc5;
  for (const b of new Uint8Array(f.buffer))
    h = Math.imul(h ^ b, 0x01000193) >>> 0;
  return h >>> 0;
}
const g9 = (x) => Number(x.toPrecision(9));   // (printf's %.9g, as the C side writes them)

const isObject = (v) => v !== null && typeof v === "object" && !Array.isArray(v);
// (a value by a name from a mod: the object's own key, never one every object has, such as constructor or __proto__)
const own = (o, k) => (o !== null && typeof o === "object" && Object.hasOwn(o, k) ? o[k] : undefined);
const put = (o, k, v) => Object.defineProperty(o, k, { value: v, writable: true, enumerable: true, configurable: true });
// (a map's file of placements, as the host's reader names it: Banc/<folder>/<map>_<Dynamic|Static>)
const MAP_FILE = /^Banc\/[A-Za-z0-9_]{1,63}\/([A-Za-z0-9_]{1,63})_(Dynamic|Static)\.bcett\.byml\.zs$/;
const idOk = (id) => typeof id === "string" && ID.test(id) && id.length <= ID_MAX;
const bytes = (s) => enc.encode(s).length;

function fileOk(f) {
  if (typeof f !== "string" || !f || f.startsWith("/") || bytes(f) > 400)
    return false;
  return f.split("/").every((p) => p && p !== "." && p !== ".." && !/[\u0000-\u001f\\:"]/.test(p));
}

function localizedOk(v, what) {
  if (v === undefined)
    return;
  const texts = typeof v === "string" ? [v] : isObject(v) && Object.keys(v).length ? Object.values(v) : null;
  if (!texts)
    throw new Error(`${what} is a string, or an object of language: string`);
  if (isObject(v))
    for (const [k, t] of Object.entries(v)) {
      if (typeof t !== "string" || bytes(t) > 16384)
        throw new Error(`${what}'s "${k.slice(0, 20)}" is not a string of at most 16384 bytes`);
      if (!k || bytes(k) > 16)
        throw new Error(`${what} has a language "${k.slice(0, 20)}" that is no language's code`);
    }
  if (typeof v === "string" && bytes(v) > 16384)
    throw new Error(`${what} is at most 16384 bytes`);
  for (const t of texts)
    if (/[\u0000-\u0009\u000b-\u001f]/.test(t))
      throw new Error(`${what} holds a control character`);
}

function pathsOk(v, what) {
  if (v === undefined)
    return;
  if (!isObject(v))
    throw new Error(`${what} is an object of paths and values`);
  for (const key of Object.keys(v)) {
    const k = key.startsWith("/") ? key.slice(1) : key;
    if (!k || k.includes("//") || k.endsWith("/") || bytes(k) > 256)
      throw new Error(`${what}'s path "${key.slice(0, 60)}" is not a path (parts between '/')`);
    if (/[\u0000-\u001f"\\]/.test(k))
      throw new Error(`${what}'s path "${key.slice(0, 60)}" holds a character a path does not`);
  }
}

function only(def, known, what) {
  for (const k of Object.keys(def))
    if (!known.includes(k))
      throw new Error(`${what} has the field "${k.slice(0, 40)}", which it does not take`);
}

// ---- the actor kit: components, add, remove, scripts (host/mod_content.c kit_ok) ----
const KIT_FIELDS = ["components", "add", "remove", "scripts"];
const REF = /^[A-Za-z0-9]{1,63}$/;
const SCRIPT = /^[A-Za-z][A-Za-z0-9_-]*(\.[A-Za-z][A-Za-z0-9_-]*)+$/;
/** A component's name as written without its "Ref" ("LifeRef" Life), for telling one named twice. */
export const refStem = (k) => (k.length > 3 && k.endsWith("Ref") ? k.slice(0, -3) : k);
/** A scripted component's name: two parts or more between '.', each a letter then letters, digits, '_' and '-'. */
export const scriptNameOk = (s) => typeof s === "string" && s.length >= 3 && s.length <= 64 && SCRIPT.test(s);

function kitOk(d, what) {
  const seen = new Set();
  const once = (ref) => {
    if (seen.has(refStem(ref)))
      throw new Error(`${what} names the component ${refStem(ref)} twice`);
    seen.add(refStem(ref));
  };
  for (const list of ["params", "components"]) {
    const v = d[list];
    if (v !== undefined && !isObject(v))
      throw new Error(`${what}'s "${list}" is an object of components`);
    if (v !== undefined && Object.keys(v).length > 64)
      throw new Error(`${what}'s "${list}" changes at most 64 components`);
    for (const [k, paths] of Object.entries(v ?? {})) {
      if (!REF.test(k))
        throw new Error(`${what}'s ${list}: "${k.slice(0, 40)}" is no component's reference (PouchContentRef)`);
      pathsOk(paths, `${what}'s ${list}.${k.slice(0, 40)}`);
      once(k);
    }
  }
  if (d.add !== undefined && (!Array.isArray(d.add) || d.add.length > 32))
    throw new Error(`${what}'s "add" is a list of at most 32 components`);
  for (const a of d.add ?? []) {
    if (!isObject(a))
      throw new Error(`${what}'s "add" holds { ref, file } or { ref, from }`);
    only(a, ["ref", "file", "from"], "a component added");
    if (typeof a.ref !== "string" || !REF.test(a.ref))
      throw new Error(`${what}'s "add": "ref" is the component's reference (LiftableRef)`);
    if ((a.file !== undefined) === (a.from !== undefined))
      throw new Error(`${what}'s "add" of ${a.ref} has "file" (a component file of its pack) or "from" (an actor whose `
        + "component it copies), one of them");
    if (a.file !== undefined && (typeof a.file !== "string" || !fileOk(a.file) || !a.file.endsWith(".bgyml")))
      throw new Error(`${what}'s "add" of ${a.ref}: "file" is a .bgyml file of the pack (Component/...)`);
    if (a.from !== undefined && (typeof a.from !== "string" || !GAME_NAME.test(a.from)))
      throw new Error(`${what}'s "add" of ${a.ref}: "from" is an actor's name`);
    once(a.ref);
  }
  if (d.remove !== undefined && (!Array.isArray(d.remove) || d.remove.length > 32))
    throw new Error(`${what}'s "remove" is a list of at most 32 components`);
  for (const r of d.remove ?? []) {
    if (typeof r !== "string" || !REF.test(r))
      throw new Error(`${what}'s "remove" holds components' references (LiftableRef)`);
    once(r);
  }
  if (d.scripts !== undefined && (!Array.isArray(d.scripts) || d.scripts.length > 16))
    throw new Error(`${what}'s "scripts" is a list of at most 16 names`);
  (d.scripts ?? []).forEach((s, i) => {
    if (!scriptNameOk(s))
      throw new Error(`${what}'s "scripts" holds scripted components' names ("mymod.Flee": parts between '.')`);
    if (d.scripts.slice(0, i).includes(s))
      throw new Error(`${what}'s "scripts" names ${s} twice`);
  });
}

// ---- trees (host/mod_content.c tree_ok) ----
/** A tree's source's kind ("AI/Enemy_Octorok.action.root.ainb": "action.root.ainb"), or null when it is not one. */
function treeRest(from) {
  if (typeof from !== "string" || !from.startsWith("AI/") || from.slice(3).includes("/") || !from.endsWith(".ainb") || !fileOk(from))
    return null;
  const dot = from.indexOf(".", 3);
  return dot > 3 && dot < from.length - 5 ? from.slice(dot + 1) : null;
}
const nodeRefOk = (v) => (typeof v === "number" && Number.isInteger(v) && v >= 0 && v < 65536)
  || (typeof v === "string" && v.length > 0 && bytes(v) < 128)
  || (isObject(v) && Object.keys(v).length === 1 && "command" in v && ((Number.isInteger(v.command) && v.command >= 0
    && v.command < 4096) || (typeof v.command === "string" && v.command.length > 0 && bytes(v.command) < 128)));
const treeValueOk = (v) => ["number", "string", "boolean"].includes(typeof v)
  || (Array.isArray(v) && v.length === 3 && v.every((x) => typeof x === "number"));
const ADD_MAX = 256;
const KINDS = ["sequence", "simultaneous", "selector.bool", "selector.int", "selector.random"];
/** One of a tree's new nodes, add[i] (host/mod_content.c add_ok): its fields' shapes. */
function addOk(d, i, ids) {
  const w = `a tree's add[${i}]`;
  if (!isObject(d))
    throw new Error(`${w} is a new node: { id, kind or class, ... }`);
  only(d, ["id", "kind", "class", "params", "inputs", "children", "cases", "default", "weights"], w);
  if (!idOk(d.id))
    throw new Error(`${w} has "id": a letter, then letters and digits, at most ${ID_MAX}`);
  if (ids.includes(d.id))
    throw new Error(`${w}: the id ${d.id} is there twice`);
  ids.push(d.id);
  const k = typeof d.kind === "string" ? KINDS.indexOf(d.kind) : -1;
  if (("kind" in d) === ("class" in d) || ("kind" in d && k < 0)
    || ("class" in d && (typeof d.class !== "string" || !d.class || bytes(d.class) > 127)))
    throw new Error(`${w} has a "kind" (sequence, simultaneous, selector.bool, selector.int, selector.random) or a "class" (one of the game's), not both`);
  for (const f of ["params", "inputs"]) {
    if (!(f in d))
      continue;
    if (!isObject(d[f]) || Object.keys(d[f]).length > 64)
      throw new Error(`${w}'s "${f}" is an object of at most 64 names and values`);
    for (const [key, v] of Object.entries(d[f]))
      if (!key || bytes(key) > 127 || !treeValueOk(v))
        throw new Error(`${w}'s ${f === "inputs" ? "input" : "parameter"} ${key.slice(0, 40)} is a number, a bool, a string or [x, y, z]`);
  }
  if (("cases" in d || "default" in d) && k !== 3)
    throw new Error(`${w}: "cases" and "default" are a selector.int's`);
  if ("weights" in d && k !== 4)
    throw new Error(`${w}: "weights" are a selector.random's`);
  const ch = d.children;
  const refs = `${w}'s children are nodes: an index, a name or id, or {"command": n}`;
  if (k === 0 || k === 1 || k === 4) {
    if (!Array.isArray(ch) || ch.length < 1 || ch.length > 255)
      throw new Error(`${w}'s "children" is a list of 1 to 255 nodes`);
    if (!ch.every(nodeRefOk))
      throw new Error(refs);
    if ("weights" in d && (!Array.isArray(d.weights) || d.weights.length !== ch.length
      || !d.weights.every((x) => typeof x === "number" && x > 0 && x <= 3.4e38)))
      throw new Error(`${w}'s "weights" are one number above 0 a child`);
  } else if (k === 2) {
    if (!isObject(ch) || Object.keys(ch).length !== 2 || !nodeRefOk(ch.true) || !nodeRefOk(ch.false))
      throw new Error(`${w}'s "children" is { true: <node>, false: <node> }`);
  } else if (k === 3) {
    if ("children" in d)
      throw new Error(`${w}: a selector.int's children are its "cases" and "default"`);
    if (!Array.isArray(d.cases) || d.cases.length < 1 || d.cases.length > 254 || !nodeRefOk(d.default))
      throw new Error(`${w} has "cases" (1 to 254 of { is, child }) and "default": a node`);
    for (const c of d.cases)
      if (!isObject(c) || Object.keys(c).length !== 2 || !Number.isInteger(c.is) || c.is < -2147483648 || c.is > 2147483647
        || !nodeRefOk(c.child))
        throw new Error(`${w}'s cases are { is: <a whole number>, child: <node> }`);
  } else if ("children" in d) {
    if (!isObject(ch) || Object.keys(ch).length > 16)
      throw new Error(`${w}'s "children" is an object of its class's slots and nodes`);
    if (!Object.values(ch).every(nodeRefOk))
      throw new Error(refs);
  }
}

/** The declarations of one mod, checked and named as host/mod_content.c does, and the files made of them. */
export class ContentPlan {
  constructor(modId, defaultLanguage = "") {
    this.mod = modId;
    this.lang = defaultLanguage ?? "";
    this.word = wordOf(modId);
    this.decls = [];   // {kind, id, name, def}
  }

  /** One declaration: its result (a game name, a placement id, a label), or throws an Error saying why. */
  declare(kind, def) {
    if (!["item", "actor", "model", "place", "text", "flag", "tree", "change"].includes(kind))
      throw new Error(`"${kind}" is not a kind of content`);
    if (this.decls.length >= DECLS_MAX)
      throw new Error(`a mod declares at most ${DECLS_MAX} things`);
    if (bytes(JSON.stringify(def)) > DEF_MAX)
      throw new Error(`a declaration is at most ${DEF_MAX} bytes as JSON`);
    if (!isObject(def))
      throw new Error("a declaration is an object");
    const id = def.id;
    const noId = kind === "text" || kind === "change";   // (a text is named by its label, a change by the placement's id)
    if (!noId && (typeof id !== "string" || !ID.test(id) || id.length > ID_MAX))
      throw new Error(`"id" is the mod's own name for it: a letter, then letters and digits, at most ${ID_MAX}`);
    for (const d of this.decls)
      if (!noId && d.kind !== "text" && d.kind !== "change" && d.id === id
          && ((["item", "actor"].includes(d.kind) && ["item", "actor"].includes(kind)) || d.kind === kind))
        throw new Error(`the id "${id}" is this mod's ${d.kind} already`);
    const name = kind === "item" || kind === "actor" ? this._actor(def, kind === "item")
      : kind === "model" ? this._model(def) : kind === "place" ? this._place(def) : kind === "flag" ? this._flag(def) : kind === "tree" ? this._tree(def)
      : kind === "change" ? this._change(def) : this._text(def);
    this.decls.push({ kind, id: noId ? "" : id, name, def });
    return name;
  }

  _find(kind, name) {
    return this.decls.find((d) => (kind === null ? ["item", "actor"].includes(d.kind) : d.kind === kind) && d.name === name);
  }

  _actor(d, item) {
    const what = item ? "an item" : "an actor";
    only(d, item ? ["id", "from", "params", "rows", "model", "skin", "animations", ...KIT_FIELDS, "name", "description", "getMessage", "pouch"]
      : ["id", "from", "params", "rows", "model", "skin", "animations", ...KIT_FIELDS], what);
    if (typeof d.from !== "string" || !GAME_NAME.test(d.from))
      throw new Error(`${what}'s "from" names the actor it copies (letters, digits and _)`);
    if (d.model !== undefined && (typeof d.model !== "string" || !this._find("model", d.model)))
      throw new Error(`${what}'s "model" is a model's name that content.model gave, declared before it`);
    const us = d.from.indexOf("_");
    const cat = us > 0 ? d.from.slice(0, us) : "Mod";
    if (bytes(cat) + 1 + 9 + 1 + bytes(d.id) >= NAME_MAX)
      throw new Error(`${what}'s name would be over 63 bytes: a shorter id (the actor it copies starts "${cat}_")`);
    kitOk(d, what);
    this._skinOk(d, what);
    this._animsOk(d, what);
    if (d.rows !== undefined && !isObject(d.rows))
      throw new Error(`${what}'s "rows" is an object of tables`);
    for (const [k, v] of Object.entries(d.rows ?? {})) {
      if (!TABLES.includes(k) || (!item && k === "PouchActorInfo"))
        throw new Error(`${what}'s rows: "${k.slice(0, 40)}" is not ActorInfo or GameActorInfo${item ? " or PouchActorInfo" : ""}`);
      pathsOk(v, `${what}'s rows.${k.slice(0, 40)}`);
    }
    if (item) {
      localizedOk(d.name, "an item's name");
      localizedOk(d.description, "an item's description");
      localizedOk(d.getMessage, "an item's getMessage");
      pathsOk(d.pouch, "an item's pouch");
      if (d.rows?.PouchActorInfo !== undefined && d.pouch !== undefined)
        throw new Error("an item's pouch row is \"pouch\" or rows.PouchActorInfo, not both");
    }
    return `${cat}_${this.word}_${d.id}`;
  }

  // an actor's "skin": texture name: its image (host/mod_content.c skin_ok)
  _skinOk(d, what) {
    if (d.skin === undefined)
      return;
    if (!isObject(d.skin) || !Object.keys(d.skin).length || Object.keys(d.skin).length > 32)
      throw new Error(`${what}'s "skin" is an object of 1 to 32 textures: { "<texture name>": "<image>.png" }`);
    if (d.model !== undefined)
      throw new Error(`${what} has a "model" or a "skin", not both`);
    for (const [k, v] of Object.entries(d.skin)) {
      if (!TEXTURE_NAME.test(k))
        throw new Error(`${what}'s skin: "${k.slice(0, 60)}" is no texture's name (letters, digits, _ . and -)`);
      if (isObject(v))
        only(v, ["file", "format"], "a skin's texture");
      const file = typeof v === "string" ? v : isObject(v) ? v.file : undefined;
      if (!fileOk(file) || !file.endsWith(".png"))
        throw new Error(`${what}'s skin of ${k.slice(0, 60)} is a .png file in the mod's folder, or { file, format }`);
      const f = skinFormat(v);
      if (!["auto", "bc7", "rgba8"].includes(f))
        throw new Error(`${what}'s skin of ${k.slice(0, 60)}: "format" is "auto", "bc7" or "rgba8"`);
    }
    const project = `${this.word}_${d.id}`;
    if (this._find("model", project))
      throw new Error(`${what}'s skin would be the model ${project}, a model of this mod's: another id`);
  }

  // an actor's "animations" (host/mod_content.c anims_ok)
  _animsOk(d, what) {
    if (d.animations === undefined)
      return;
    if (!Array.isArray(d.animations) || !d.animations.length || d.animations.length > 8)
      throw new Error(`${what}'s "animations" is a list of 1 to 8 animation files`);
    for (const list of ["params", "components"])
      for (const k of Object.keys(isObject(d[list]) ? d[list] : {}))
        if (refStem(k) === "Animation")
          throw new Error(`${what} changes its Animation component and has "animations": the animations go into that component, so one of them`);
    for (const a of d.animations) {
      if (isObject(a))
        only(a, ["file", "order"], "an animation");
      const f = animFile(a);
      if (!fileOk(f) || !(f.endsWith(".anim.bfres") || f.endsWith(".anim.bfres.zs")))
        throw new Error(`${what}'s animations are .anim.bfres (or .anim.bfres.zs) files in the mod's folder, or { file, order }`);
      if (isObject(a) && a.order !== undefined && !["first", "last"].includes(a.order))
        throw new Error(`${what}'s animation ${f.split("/").at(-1).slice(0, 60)}: "order" is "first" (before the game's) or "last"`);
    }
  }

  _model(d) {
    only(d, ["id", "file", "textures"], "a model");
    if (!fileOk(d.file) || !d.file.endsWith(".bfres.zs"))
      throw new Error("a model's \"file\" is its .bfres.zs file in the mod's folder (\"models/x.bfres.zs\")");
    if (d.textures !== undefined && (!Array.isArray(d.textures) || d.textures.length > 64))
      throw new Error("a model's \"textures\" is a list of at most 64 files");
    const seen = [];
    for (const t of d.textures ?? []) {
      const f = modelTextureFile(t);
      const png = typeof f === "string" && f.endsWith(".png");
      if (isObject(t))
        only(t, ["file", "format", "srgb"], "a model's texture");
      if (!fileOk(f) || !(png || (typeof t === "string" && f.endsWith(".bntx.zs"))))
        throw new Error("a model's textures are .bntx.zs files in the mod's folder, or .png images (\"x.png\" or { file, format, srgb })");
      const leaf = f.split("/").at(-1);
      if (!leaf.startsWith(this.word + "_"))
        throw new Error(`a model's texture file is named ${this.word}_<name>${png ? ".png" : ".bntx.zs"}, so it is no game texture and no other `
          + `mod's ("${leaf.slice(0, 60)}")`);
      if (isObject(t) && t.format !== undefined && !["bc7", "rgba8"].includes(t.format))
        throw new Error(`a model's texture ${leaf.slice(0, 60)}: "format" is "bc7" or "rgba8"`);
      if (isObject(t) && t.srgb !== undefined && typeof t.srgb !== "boolean")
        throw new Error(`a model's texture ${leaf.slice(0, 60)}: "srgb" is true (colour) or false (data: normals, masks)`);
      const name = textureNameOf(f);
      if (seen.includes(name))
        throw new Error(`a model names the texture ${name.slice(0, 60)} twice`);
      seen.push(name);
    }
    const name = `${this.word}_${d.id}`;
    const skinned = this.decls.find((e) => ["item", "actor"].includes(e.kind) && e.def.skin !== undefined && e.id === d.id);
    if (skinned)
      throw new Error(`a model's name ${name} is the skin of this mod's ${skinned.kind} ${skinned.id} already: another id`);
    return name;
  }

  static placeFiles(d) {
    const layer = d.layer === "static" ? "Static" : "Dynamic";
    const child = d.age !== "adult", adult = d.age !== "child";
    return [child && `Banc/${d.map}/${d.map}_Child_${layer}.bcett.byml.zs`, adult && `Banc/${d.map}/${d.map}_Adult_${layer}.bcett.byml.zs`]
      .filter(Boolean);
  }

  _change(d) {
    only(d, ["file", "placement", "actor", "params"], "a change");
    if (typeof d.file !== "string" || !CHANGE_FILE.test(d.file))
      throw new Error("a change's \"file\" is the placement's map file, as read.placements gives it "
        + "(Banc/<folder>/<map>_Dynamic.bcett.byml.zs or _Static)");
    const m = typeof d.placement === "string" ? /^(?:0[xX])?([0-9a-fA-F]{16})$/.exec(d.placement) : null;
    if (!m || /^0+$/.test(m[1]))
      throw new Error("a change's \"placement\" is the placement's id: 16 hex digits (as content.read.placements gives it)");
    if (d.actor !== undefined && (typeof d.actor !== "string" || !GAME_NAME.test(d.actor)))
      throw new Error("a change's \"actor\" is an actor's game name");
    if (d.params !== undefined && !isObject(d.params))
      throw new Error("a change's \"params\" is an object (keys of its Dynamic)");
    for (const [k, v] of Object.entries(d.params ?? {})) {
      if (!GAME_NAME.test(k))
        throw new Error(`a change's params are keys of letters, digits and _ ("${k.slice(0, 40)}" is not)`);
      if (!["string", "number", "boolean"].includes(typeof v))
        throw new Error(`a change's param "${k.slice(0, 40)}" is a string, a number or a boolean`);
    }
    if (d.actor === undefined && !Object.keys(d.params ?? {}).length)
      throw new Error("a change changes something: \"actor\", \"params\" or both");
    return "0x" + m[1].toLowerCase();
  }

  _place(d) {
    only(d, ["id", "map", "actor", "position", "rotation", "scale", "params", "age", "layer"], "a placement");
    if (typeof d.map !== "string" || !GAME_NAME.test(d.map))
      throw new Error("a placement's \"map\" is a map's name (KokiriForest)");
    if (typeof d.actor !== "string" || !GAME_NAME.test(d.actor))
      throw new Error("a placement's \"actor\" is an actor's game name");
    const other = /_(M[0-9a-f]{8})_/.exec(d.actor);
    if (other && other[1] !== this.word && !this._find(null, d.actor))
      throw new Error(`a placement's actor "${d.actor.slice(0, 63)}" is another mod's: a mod places its own and the game's`);
    const nums = (v, n) => Array.isArray(v) && v.length === n && v.every((x) => typeof x === "number" && x <= 1e7 && x >= -1e7);
    if (!nums(d.position, 3))
      throw new Error("a placement's \"position\" is [x, y, z]");
    if (d.rotation !== undefined && !nums(d.rotation, 3))
      throw new Error("a placement's \"rotation\" is [x, y, z] in degrees");
    if (d.scale !== undefined && !nums(d.scale, 3))
      throw new Error("a placement's \"scale\" is [x, y, z]");
    if (d.params !== undefined && !isObject(d.params))
      throw new Error("a placement's \"params\" is an object (its Dynamic)");
    if (d.age !== undefined && !["child", "adult", "both"].includes(d.age))
      throw new Error("a placement's \"age\" is \"child\", \"adult\" or \"both\"");
    if (d.layer !== undefined && !["dynamic", "static"].includes(d.layer))
      throw new Error("a placement's \"layer\" is \"dynamic\" or \"static\"");
    const file = `Banc/${d.map}/${d.map}_${d.age === "adult" ? "Adult" : "Child"}_${d.layer === "static" ? "Static" : "Dynamic"}.bcett.byml.zs`;
    return placeHash(this.mod, file, d.id);
  }

  // A flag: its op of the flags patch (host/mod_patch.c read_flag_op's rules, said as a flag)
  _flag(d) {
    only(d, ["id", "kind", "default", "values", "reset", "bind"], "a flag");
    // (bind: what the game keeps it set to, host/mod_content.c flag_ok: game.playSong sets the ones bound to "ocarina.sung")
    if (d.bind !== undefined) {
      if (d.bind !== "ocarina.sung")
        throw new Error("a flag's \"bind\" is \"ocarina.sung\"");
      if (d.kind !== "bool")
        throw new Error("a flag with \"bind\" is a bool");
    }
    const nameOk = (v) => typeof v === "string" && v.length > 0 && bytes(v) < 256 && !/[\u0000-\u001f\u007f]/.test(v);
    if (!FLAG_KINDS.includes(d.kind))
      throw new Error("a flag: an op without \"kind\" (bool, int, float, uint, enum or string)");
    if (d.kind === "enum") {
      if (!Array.isArray(d.values) || !d.values.length || d.values.length > 512)
        throw new Error("a flag: an enum flag has \"values\", a list of 1 to 512 names");
      const seen = new Set();
      for (const v of d.values) {
        if (!nameOk(v))
          throw new Error("a flag: an enum flag's values are names of 1 to 255 bytes of text");
        if (seen.has(flagHash(v)))
          throw new Error(`a flag: an enum flag's values are named twice ("${v.slice(0, 60)}")`);
        seen.add(flagHash(v));
      }
    } else if (d.values !== undefined) {
      throw new Error("a flag: only an enum flag has \"values\"");
    }
    const v = d.default;
    if (v !== undefined) {
      const ok = d.kind === "bool" ? typeof v === "boolean"
        : d.kind === "int" ? Number.isInteger(v) && v >= -2147483648 && v <= 2147483647
        : d.kind === "uint" ? Number.isInteger(v) && v >= 0 && v <= 4294967295
        : d.kind === "float" ? typeof v === "number" && Math.abs(v) <= 3.4028234663852886e38
        : d.kind === "string" ? typeof v === "string" && bytes(v) < 64 && !/[\u0000-\u001f\u007f]/.test(v)
        : typeof v === "string" && d.values.includes(v);
      if (!ok)
        throw new Error("a flag: " + {
          bool: "a bool flag's default is true or false",
          int: "an int flag's default is a whole number of 32 bits (-2147483648 to 2147483647)",
          uint: "a uint flag's default is a whole number from 0 to 4294967295",
          float: "a float flag's default is a number a float holds",
          string: typeof v === "string" && bytes(v) < 64 ? "a string flag's default holds a control character"
            : "a string flag's default is text of at most 63 bytes",
          enum: "an enum flag's default is one of its \"values\"" }[d.kind]);
    }
    if (d.reset !== undefined && !(Number.isInteger(d.reset) && d.reset >= 0 && d.reset <= 2147483647))
      throw new Error("a flag: \"reset\" is the game's ResetTypeValue bits, a whole number from 0 to 2147483647");
    return `${this.word}.${d.id}`;
  }

  _tree(d) {
    only(d, ["id", "from", "add", "patch"], "a tree");
    const rest = treeRest(d.from);
    if (!rest)
      throw new Error("a tree's \"from\" is a behaviour tree of the pack: \"AI/<name>.<kind>.ainb\"");
    if (d.patch !== undefined && (!Array.isArray(d.patch) || d.patch.length > 256))
      throw new Error("a tree's \"patch\" is a list of at most 256 changes");
    if (d.add !== undefined && (!Array.isArray(d.add) || d.add.length > ADD_MAX))
      throw new Error(`a tree's "add" is a list of at most ${ADD_MAX} new nodes`);
    const ids = [];
    (d.add ?? []).forEach((o, i) => addOk(o, i, ids));
    (d.patch ?? []).forEach((o, i) => {
      const op = isObject(o) && typeof o.op === "string" ? o.op : null;
      const known = op === "param" || op === "input" ? ["op", "node", "name", "value"] : op === "blackboard" ? ["op", "name", "value"]
        : op === "link" ? ["op", "node", "link", "to"] : op === "root" ? ["op", "command", "to"] : null;
      if (!known)
        throw new Error(`a tree's patch[${i}] has "op" "param", "input", "blackboard", "link" or "root"`);
      only(o, known, `a tree's patch[${i}]`);
      const valued = op !== "link" && op !== "root";
      if (valued && (typeof o.name !== "string" || !o.name || bytes(o.name) > 127))
        throw new Error(`a tree's patch[${i}] has "name", the parameter's name`);
      if ((op === "param" || op === "input" || op === "link") && !nodeRefOk(o.node))
        throw new Error(`a tree's patch[${i}] has "node": the node's index, or its name`);
      if (valued && !treeValueOk(o.value))
        throw new Error(`a tree's patch[${i}] has "value": a number, a bool, a string or [x, y, z]`);
      if (op === "link" && !(typeof o.link === "number" && Number.isInteger(o.link) && o.link >= 0 && o.link <= 255))
        throw new Error(`a tree's patch[${i}] has "link": which of the node's links (0, 1...)`);
      if (op === "root" && !((Number.isInteger(o.command) && o.command >= 0 && o.command < 4096)
        || (typeof o.command === "string" && o.command.length > 0 && bytes(o.command) < 128)))
        throw new Error(`a tree's patch[${i}] has "command": the command's index, or its name`);
      if ((op === "link" || op === "root") && !nodeRefOk(o.to))
        throw new Error(`a tree's patch[${i}] has "to": the node it leads to`);
    });
    const name = `${this.word}_${d.id}.${rest.slice(0, -5)}`;
    if (bytes(name) >= NAME_MAX)
      throw new Error("a tree's name would be over 63 bytes: a shorter id");
    return name;
  }

  _text(d) {
    only(d, ["file", "label", "text"], "a text");
    if (typeof d.file !== "string" || !fileOk(d.file) || !d.file.endsWith(".msbt"))
      throw new Error("a text's \"file\" is a message file in the archives (ActorMsg/PouchContent.msbt)");
    if (typeof d.label !== "string" || !d.label || bytes(d.label) > 255)
      throw new Error("a text's \"label\" is 1 to 255 bytes");
    if (/[\u0000-\u001f"\\]/.test(d.label))
      throw new Error("a text's label holds a character a label does not");
    if (d.text === undefined)
      throw new Error("a text has \"text\"");
    localizedOk(d.text, "a text's text");
    return d.label.slice(0, 63);
  }

  /** plan.json: the declarations, in their order. */
  plan() {
    return { content: 1, mod: this.mod, decls: this.decls.map((d) => ({ kind: d.kind, def: d.def })) };
  }

  /** The text of a localized value for an archive ("Mals/USen.Product.100.sarc.zs"), or undefined. */
  _textFor(v, archive) {
    if (v === undefined)
      return undefined;
    if (typeof v === "string")
      return v;
    const code = archive.split("/").at(-1).split(".")[0];
    const langOf = (c) => c === "CNzh" ? "zh-Hans" : c === "TWzh" ? "zh-Hant" : c.length === 4 ? c.slice(2) : c;
    for (const k of [code, langOf(code), this.lang, langOf(this.lang), "en"])
      if (k && Object.hasOwn(v, k) && typeof v[k] === "string")
        return v[k];
    const first = Object.values(v)[0];
    return typeof first === "string" ? first : undefined;
  }

  /** The files made of the declarations, as the game makes them: {path: parsed JSON, or text for a pack's spec, or
   *  {from} for one of the mod's own files}. romfs: the fake RomFS's file names. */
  outputs(romfs = DEFAULT_ROMFS) {
    const out = {};
    const actors = this.decls.filter((d) => d.kind === "item" || d.kind === "actor");
    for (const table of TABLES) {
      const target = romfs.tables?.[table];
      if (!target)
        continue;
      const rows = [];
      for (const d of actors) {
        if (table === "PouchActorInfo" && d.kind !== "item")
          continue;
        const over = table === "PouchActorInfo" && d.def.pouch !== undefined ? d.def.pouch : d.def.rows?.[table];
        const op = { op: "add", key: d.name, from: d.def.from };
        const model = d.def.model, skin = d.def.skin !== undefined;
        if (over !== undefined || ((model || skin) && table === "ActorInfo"))
          op.set = { ...(over ?? {}), ...(model && table === "ActorInfo" ? { ModelProjectName: model, FmdbName: model } : {}),
            ...(skin && table === "ActorInfo" ? { ModelProjectName: `${this.word}_${d.id}` } : {}) };
        rows.push(op);
      }
      if (rows.length)
        out[`patches/rows-${table}.json`] = { description: "the content stage: new actors' rows", target, rows };
    }
    const files = [];
    for (const d of this.decls) {
      const f = d.kind === "item" ? "ActorMsg/PouchContent.msbt" : d.kind === "text" ? d.def.file : null;
      if (f && !files.includes(f))
        files.push(f);
    }
    for (const archive of romfs.mals ?? [])
      files.forEach((file, fi) => {
        const texts = [];
        const set = (label, v) => {
          const t = this._textFor(v, archive);
          if (t !== undefined)
            texts.push({ op: "set", label, text: t });
        };
        for (const d of this.decls) {
          if (d.kind === "item" && file === "ActorMsg/PouchContent.msbt") {
            set(`${d.name}_Name`, d.def.name);
            set(`${d.name}_Caption`, d.def.description);
            set(`${d.name}_GetCaption`, d.def.description);
            set(`${d.name}_GetMessage`, d.def.getMessage ?? d.def.name);
          } else if (d.kind === "text" && d.def.file === file) {
            set(d.def.label, d.def.text);
          }
        }
        if (texts.length) {
          const code = archive.split("/").at(-1).split(".")[0];
          out[`patches/texts-${code}-${fi}.json`] = { description: "the content stage: texts", target: archive, file, texts };
        }
      });
    const placeFiles = [];
    for (const d of this.decls)
      if (d.kind === "place")
        for (const f of ContentPlan.placeFiles(d.def))
          if (!placeFiles.includes(f))
            placeFiles.push(f);
    placeFiles.forEach((file, fi) => {
      const placements = [];
      for (const d of this.decls) {
        if (d.kind !== "place" || !ContentPlan.placeFiles(d.def).includes(file))
          continue;
        const t = d.def.position.map((x) => g9(x));
        const r = (d.def.rotation ?? [0, 0, 0]).map((x) => g9(x * (Math.PI / 180)));
        const s = (d.def.scale ?? [1, 1, 1]).map((x) => g9(x));
        const value = { Gyaml: d.def.actor, SRTHash: srtHash([...(d.def.scale ?? [1, 1, 1]), ...(d.def.rotation ?? [0, 0, 0])
          .map((x) => x * (Math.PI / 180)), ...d.def.position]), Translate: t };
        if (d.def.rotation !== undefined)
          value.Rotate = r;
        if (d.def.scale !== undefined)
          value.Scale = s;
        if (d.def.params !== undefined && Object.keys(d.def.params).length)
          value.Dynamic = d.def.params;
        placements.push({ op: "add", hash: placeHash(this.mod, file, d.id), value });
      }
      out[`patches/place-${fi}.json`] = { description: "the content stage: placements", target: file, placements };
    });
    const changeFiles = [];
    for (const d of this.decls)
      if (d.kind === "change" && !changeFiles.includes(d.def.file))
        changeFiles.push(d.def.file);
    changeFiles.forEach((file, fi) => {
      const placements = [];
      for (const d of this.decls) {
        if (d.kind !== "change" || d.def.file !== file)
          continue;
        if (d.def.actor !== undefined)
          placements.push({ op: "set", hash: d.name, path: "Gyaml", value: d.def.actor });
        for (const [k, v] of Object.entries(d.def.params ?? {}))
          placements.push({ op: "set", hash: d.name, path: `Dynamic/${k}`, value: v });
      }
      out[`patches/change-${fi}.json`] = { description: "the content stage: changed placements", target: file, placements };
    });
    const flags = this.decls.filter((d) => d.kind === "flag");
    if (flags.length && romfs.flags)
      out["patches/flags.json"] = { description: "the content stage: new flags", target: romfs.flags, flags: flags.map((d) => ({
        op: "add", name: d.name, kind: d.def.kind,
        ...Object.fromEntries(["default", "values", "reset"].filter((k) => d.def[k] !== undefined).map((k) => [k, d.def[k]])) })) };
    // (a component change's value that names one of the mod's trees: the reference the game reads)
    const treeOf = (v) => (typeof v === "string" ? this.decls.find((t) => t.kind === "tree" && t.name === v) : undefined);
    const valueOf = (v) => (treeOf(v) ? `Work/AI/Root/${v}.ain` : v);
    for (const d of actors) {
      let spec = `longshot content pack 1\nname ${d.name}\nfrom ${d.def.from}\n`;
      const model = d.def.model;
      let mi = {};
      const trees = [];
      for (const list of ["params", "components"])
        for (const [k, v] of Object.entries(d.def[list] ?? {})) {
          const ref = list === "params" && !k.endsWith("Ref") ? k + "Ref" : k;
          if ((model || d.def.skin !== undefined) && refStem(k) === "ModelInfo") {
            mi = v;
            continue;
          }
          spec += `component ${ref} packs/${d.name}/${ref}.json\n`;
          const ops = Object.entries(v).map(([p, value]) => ({ op: "set", path: p, value: valueOf(value) }));
          for (const value of Object.values(v))
            if (treeOf(value) && !trees.includes(treeOf(value)))
              trees.push(treeOf(value));
          if (ops.length)
            out[`packs/${d.name}/${ref}.json`] = { target: "component", ops };
        }
      for (const a of d.def.add ?? [])
        spec += a.file !== undefined ? `add-file ${a.ref} ${a.file}\n` : `add-from ${a.ref} ${a.from}\n`;
      for (const r of d.def.remove ?? [])
        spec += `remove ${r}\n`;
      for (const t of trees)
        spec += `tree ${t.id} trees/${t.name}.json AI/${t.name}.ainb\n`;
      if (model) {
        spec += `component ModelInfoRef packs/${d.name}/ModelInfoRef.json\nmodel ${model} ${model}\n`;
        out[`packs/${d.name}/ModelInfoRef.json`] = { target: "component", ops: [
          { op: "set", path: "ModelProjectName", value: model }, { op: "set", path: "FmdbName", value: model },
          ...Object.entries(mi).map(([p, value]) => ({ op: "set", path: p, value: valueOf(value) }))] };
      }
      if (d.def.animations !== undefined) {
        spec += `component AnimationRef packs/${d.name}/AnimationRef.json\n`;
        let first = 0;
        const ops = d.def.animations.map((a, k) => {
          spec += `anim Model/${this.word}_${d.id}_A${k}.anim.bfres.zs\n`;
          const f = animFile(a);
          out[`romfs/Model/${this.word}_${d.id}_A${k}.anim.bfres.zs`] = { from: f.endsWith(".zs") ? f : `zs:${f}` };
          return { op: "add", path: isObject(a) && a.order === "last" ? "AnimationResources/-" : `AnimationResources/${first++}`,
            value: { ModelProjectName: `${this.word}_${d.id}_A${k}` } };
        });
        out[`packs/${d.name}/AnimationRef.json`] = { target: "component", ops };
      }
      if (d.def.skin !== undefined) {
        const project = `${this.word}_${d.id}`;
        spec += `component ModelInfoRef packs/${d.name}/ModelInfoRef.json\nskin-model ${project}\n`;
        Object.entries(d.def.skin).forEach(([t, v], k) => {
          spec += `skin ${t} ${skinFormat(v)} skins/${d.name}/${k}.png\n`;
          out[`skins/${d.name}/${k}.png`] = { from: skinFile(v) };
        });
        out[`packs/${d.name}/ModelInfoRef.json`] = { target: "component", ops: [
          { op: "set", path: "ModelProjectName", value: project },
          ...Object.entries(mi).map(([p, value]) => ({ op: "set", path: p, value: valueOf(value) }))] };
      }
      out[`packs/${d.name}.txt`] = spec;
    }
    for (const d of this.decls)
      if (d.kind === "tree")
        out[`trees/${d.name}.json`] = { tree: 1, name: d.name, from: d.def.from, ...(d.def.add?.length ? { add: d.def.add } : {}),
          patch: d.def.patch ?? [] };
    for (const d of this.decls)
      if (d.kind === "model") {
        out[`romfs/Model/${d.name}.${d.name}.bfres.zs`] = { from: d.def.file };
        for (const t of d.def.textures ?? []) {
          const f = modelTextureFile(t);
          out[`romfs/Tex/${textureNameOf(f)}.bntx.zs`] = { from: f.endsWith(".png")
            ? `bntx:${(isObject(t) && t.format) || "bc7"}-${isObject(t) && t.srgb === false ? "unorm" : "srgb"}:${f}` : f };
        }
      }
    out["plan.json"] = this.plan();
    return out;
  }

  /** What would not apply against the fake RomFS: the actors copied it has no pack of, the maps it has not. */
  problems(romfs = DEFAULT_ROMFS) {
    const problems = [];
    const mine = new Set(this.decls.filter((d) => d.kind === "item" || d.kind === "actor").map((d) => d.name));
    for (const d of this.decls) {
      if ((d.kind === "item" || d.kind === "actor") && romfs.actors && !romfs.actors.includes(d.def.from) && !mine.has(d.def.from))
        problems.push(`${d.name} copies ${d.def.from}, which has no pack (Pack/Actor/${d.def.from}.pack.zs): it is not added`);
      if (d.kind === "place" && romfs.maps)
        for (const f of ContentPlan.placeFiles(d.def))
          if (!romfs.maps.includes(f))
            problems.push(`placement ${d.id}: ${f} is not a file of the game's: it is not added`);
      if (d.kind === "change" && romfs.maps && !romfs.maps.includes(d.def.file))
        problems.push(`change of ${d.name}: ${d.def.file} is not a file of the game's: it is not made`);
      if (d.kind === "flag" && !romfs.flags)
        problems.push(`flag ${d.id}: the game has no flag list (GameData/GameDataList): it is not added`);
      if (d.kind === "place" && romfs.actors && !romfs.actors.includes(d.def.actor) && !mine.has(d.def.actor))
        problems.push(`placement ${d.id}: ${d.def.actor} is no actor of the game's or this mod's`);
    }
    return problems;
  }
}

/**
 * The content module's host: its own realm (lib/fake-game.js makeRealm), context "content", where "longshot",
 * "longshot/log" and "longshot/content" resolve and the mod's own files; every call of longshot/content declares into
 * `plan`. Run once, before the mod's entry, as the game runs it before its first frame.
 */
export class FakeContentStage {
  constructor(owner, makeRealm, schema, memberName, functions) {
    this.owner = owner;
    this.manifest = owner.manifest;
    this.modDir = owner.modDir;
    this._makeRealm = makeRealm;
    this._schema = schema;
    this._memberName = memberName;
    this._functions = functions;
    this.plan = new ContentPlan(this.manifest.id, this.manifest.defaultLanguage ?? "");
  }

  async run(inside, limitMs) {
    const { context, realm } = this._makeRealm(`content ${this.manifest.id}`, (op, a, b) => this._bridge(op, a, b));
    const modules = new Map();
    // (a TypeScript mod's content module is its source, src/content.ts, compiled as it is loaded, as the entry is)
    if (isTypeScriptMod(this.modDir) || isTypeScript(this.manifest.content))
      await loadCompiler(this.modDir);
    const load = (file) => {
      if (!modules.has(file)) {
        const source = isTypeScript(file) ? compileFile(file, this.modDir) : fs.readFileSync(file, "utf8");
        modules.set(file, new vm.SourceTextModule(source, { context, identifier: pathToFileURL(file).href }));
      }
      return modules.get(file);
    };
    const loadJson = (file) => {   // (a JSON module: lib/fake-files.js, as host/modapi/runtime.c)
      if (!modules.has("json:" + file))
        modules.set("json:" + file, jsonModule(this.modDir, file, context));
      return modules.get("json:" + file);
    };
    const linker = async (specifier, referencing, extra) => {
      const json = importKind(specifier, extra?.attributes);
      if (specifier === "longshot" || specifier.startsWith("longshot/")) {
        if (!CONTENT_MODULES.has(specifier))
          throw new Error(`import "${specifier}" in the content module: it runs before the game, with no game API; it `
            + "imports \"longshot\", \"longshot/log\", \"longshot/content\", \"longshot/settings\", \"longshot/files\" and its mod's "
            + "own files (spec 6.2)");
        const obj = realm.modules[specifier];
        const names = Object.keys(obj);
        return new vm.SyntheticModule([...names, "default"], function init() {
          for (const name of names)
            this.setExport(name, obj[name]);
          this.setExport("default", obj);
        }, { context, identifier: `longshot:${specifier}` });
      }
      if (!specifier.startsWith("./") && !specifier.startsWith("../"))
        throw new Error(`import "${specifier}" in the content module: it imports the API's modules and its mod's own files`);
      const target = path.join(path.dirname(fileURLToPath(referencing.identifier)), specifier);
      if (json)
        return loadJson(path.resolve(target));
      return load(inside(this.modDir, resolveSourceImport(target) ?? target));
    };
    const contentFile = path.join(this.modDir, this.manifest.content);
    const entry = load(inside(this.modDir, contentFile));
    try {
      await entry.link(linker);
      await entry.evaluate({ timeout: limitMs });
    } catch (err) {
      let d;
      try {
        d = err instanceof Error ? { name: err.name, message: err.message } : JSON.parse(realm.describe(err));
      } catch {
        d = { name: "Error", message: String(err) };
      }
      throw new Error(`its content module (${this.manifest.content}) failed: ${d.name}: ${d.message}: nothing of its `
        + "content is added");
    } finally {
      realm.dispose?.();
    }
    return this.plan;
  }

  _bridge(op, a, b) {
    try {
      let value = null;
      if (op === "enter" || op === "call") {
        const f = this._functions.get(a);
        const what = this._memberName(a, "()");
        if (!f.contexts.includes("content"))
          throw new ApiError("ContextError", `${what} cannot be called from the content module (it runs before the game, `
            + "with no game API; spec 6.2)");
        if (f.permission !== "none" && !this.owner.granted.has(f.permission))
          throw new ApiError("PermissionError", `${what} needs the permission "${f.permission}": add it to mod.json's `
            + "\"permissions\"", { permission: f.permission });
        if (op === "call") {
          const args = JSON.parse(b);
          if (a.startsWith("content.")) {
            try {
              value = this.plan.declare(a.slice(8), args[0]);
            } catch (err) {
              if (err instanceof ApiError)
                throw err;
              throw new ApiError("ArgumentError", `${what}: ${err.message}`);
            }
          } else if (a === "settings.get") {   // (the mod's settings as the game has them: read only, the schema's contexts)
            value = services[a](this.owner, ...args);
          } else if (a.startsWith("files.")) {   // (the mod's own files, read at the call: lib/fake-files.js)
            value = services[a](this.owner, ...args);
            if (f.returns?.kind === "bytes")
              value = { $bytes: Array.from(value) };
          } else {   // (has() and log: the game's own fakes, the lines in the mod's log under "content")
            value = services[a]({ hasFeature: (n) => this.owner.hasFeature(n),
              _log: (level, parts) => this.owner._log(level, parts, "content") }, ...args);
          }
        }
      } else if (op === "enterEvent" || op === "subscribe") {
        throw new ApiError("ContextError", `${this._memberName(a, ".on()")} cannot be called from the content module (it has `
          + "no frames and no events)");
      } else if (op === "frame") {
        value = 0;
      } else if (op === "constant") {
        value = { api: this._schema.version, longshot: "0.0.0-fake", gameBuild: "0000000000000000000000000000000000000000" };
      } else if (op === "fault") {
        // (a rejection in the content module: its evaluation says it)
      } else {
        throw new ApiError("ContextError", `the content module has no ${op}`);
      }
      return JSON.stringify({ value: value ?? null });
    } catch (err) {
      if (err instanceof ApiError)
        return JSON.stringify({ error: { name: err.name, message: err.message, fields: err.fields } });
      return JSON.stringify({ error: { name: "HostError", message: `fake game: ${err.stack}` } });
    }
  }
}

// ---- longshot/content's read (content.read, host/modapi/content_read.c over host/mod_read.c) ----
//
// The game's data a test gives (game.contentData): { tables: { ActorInfo: [{ __RowId, ... }] }, texts: { USen:
// { "ActorMsg/Enemy.msbt": { label: text } } }, language }. The calls check their arguments as the host does (at the call),
// and their Promises settle at the next frame, as the game's reader thread's do. The game reads its rows and texts after
// every mod's changes: here the content stages' rows and texts patches (each mod's outputs, in load order) are applied
// over what the test gave, as the RomFS layers serve them; patch files a mod ships itself are not.

/** The text archive's code of a language (host/mod_read.c mod_read_archive_code): a code as it is, or a language tag */
const ARCHIVE_CODES = ["USen", "EUen", "EUfr", "USfr", "EUde", "EUit", "EUes", "USes", "USpt", "EUnl", "EUpl", "EUru",
  "JPja", "KRko", "CNzh", "TWzh"];
const LANGUAGE_TAGS = { "en-us": "USen", "en-gb": "EUen", fr: "EUfr", "fr-ca": "USfr", de: "EUde", it: "EUit", es: "EUes",
  "es-419": "USes", "pt-br": "USpt", nl: "EUnl", pl: "EUpl", ru: "EUru", ja: "JPja", ko: "KRko", "zh-hans": "CNzh",
  "zh-hant": "TWzh", en: "USen", pt: "USpt", "fr-fr": "EUfr", "es-es": "EUes", "es-mx": "USes", "de-de": "EUde",
  "it-it": "EUit", "ja-jp": "JPja", "ko-kr": "KRko", "zh-cn": "CNzh", "zh-tw": "TWzh", zh: "CNzh", "ru-ru": "EUru",
  "nl-nl": "EUnl", "pl-pl": "EUpl" };
// (a path inside a row, "a/0/b": set where the row has it, added where not)
function setPath(obj, path, value) {
  const parts = String(path).split("/").map((p) => p.replaceAll("~1", "/").replaceAll("~0", "~"));
  let o = obj;
  for (let i = 0; i < parts.length - 1; i++) {
    if (o[parts[i]] === null || typeof o[parts[i]] !== "object")
      o[parts[i]] = {};
    o = o[parts[i]];
  }
  o[parts[parts.length - 1]] = structuredClone(value);
}

export function archiveCode(language) {
  if (ARCHIVE_CODES.includes(language))
    return language;
  return LANGUAGE_TAGS[String(language).toLowerCase()] ?? null;
}

const TABLE_NAME = /^[A-Za-z0-9]{1,64}$/;
function messageFileOk(f) {
  return typeof f === "string" && f.length >= 1 && f.length <= 200 && /^[A-Za-z0-9_.\-/]+$/.test(f)
    && f.split("/").every((p) => p !== "" && p !== "." && p !== "..");
}
const LABEL_MAX = 255;
const NAME_FILES = ["ActorMsg/PouchContent.msbt", "ActorMsg/Enemy.msbt", "ActorMsg/Npc.msbt"];

/** What longshot/content's read answers from: the game's data as a test gives it (game.contentData) */
export class FakeContentData {
  constructor() {
    this.tables = {};
    this.texts = {};
    this.components = {};
    this.placed = {};
    this.language = "en-US";
  }

  set({ tables, texts, language, components, placements } = {}) {
    if (placements !== undefined) {
      for (const [map, list] of Object.entries(placements))
        if (!GAME_NAME.test(map) || !Array.isArray(list))
          throw new Error(`contentData(): placements are { map: [{ id, actor, position?, params?, layer? }] } (${map})`);
      this.placed = Object.fromEntries(Object.entries(placements).map(([map, list]) => [map, list.map((p) => {
        if (!p || typeof p.id !== "string" || !/^[0-9a-f]{16}$/.test(p.id) || typeof p.actor !== "string")
          throw new Error(`contentData(): a placement of ${map} has an id (16 lower-case hex digits) and an actor`);
        const layer = p.layer ?? "dynamic";
        // (its file, as the host's reader names it: Banc/<folder>/<map>_<Dynamic|Static>; the folder the map's name
        //  without its age when the test gives none)
        const file = p.file ?? `Banc/${map.replace(/_(Child|Adult)$/, "")}/${map}_${layer === "static" ? "Static" : "Dynamic"}.bcett.byml.zs`;
        return { id: p.id, actor: p.actor, layer, file, ...(typeof p.name === "string" ? { name: p.name } : {}),
          position: p.position ?? [0, 0, 0], params: p.params ?? {} };
      })]));
    }
    if (components !== undefined) {
      for (const [actor, comps] of Object.entries(components))
        if (!GAME_NAME.test(actor) || !isObject(comps))
          throw new Error(`contentData(): components are { actor: { reference: values } } (${actor})`);
      this.components = structuredClone(components);
    }
    if (tables !== undefined) {
      for (const [name, rows] of Object.entries(tables)) {
        if (!TABLE_NAME.test(name) || !Array.isArray(rows))
          throw new Error(`contentData(): a table is { name: [rows with __RowId] } (${name})`);
      }
      this.tables = structuredClone(tables);
    }
    if (texts !== undefined) {
      for (const code of Object.keys(texts))
        if (!ARCHIVE_CODES.includes(code))
          throw new Error(`contentData(): texts are by an archive's code (USen, EUfr...), not ${code}`);
      this.texts = structuredClone(texts);
    }
    if (language !== undefined) {
      if (!archiveCode(language))
        throw new Error(`contentData(): the game's language ${language} is none the game has`);
      this.language = language;
    }
  }

  // (as the host's archive_of: a language with no archive in this game, the game's own included, is ArgumentError)
  _archive(what, options, texts = this.texts) {
    const lang = options && options.language !== undefined ? options.language : this.language;
    const code = typeof lang === "string" ? archiveCode(lang) : null;
    if (!code || !Object.hasOwn(texts, code))
      throw new ApiError("ArgumentError", `${what}: no text archive of the language ${JSON.stringify(lang)} in this game `
        + "(an archive's code such as USen, or a language such as en-GB)");
    return texts[code];
  }

  // The test's data with the content stages' rows and texts patches applied (outputs: each mod's, in load order)
  _merged(outputs) {
    const tables = structuredClone(this.tables), texts = structuredClone(this.texts);
    for (const out of outputs)
      for (const [rel, patch] of Object.entries(out ?? {})) {
        if (!rel.startsWith("patches/") || !patch || typeof patch !== "object")
          continue;
        const t = /^RSDB\/([A-Za-z0-9]+)\.Product\./.exec(patch.target ?? "");
        if (t && Array.isArray(patch.rows) && Array.isArray(own(tables, t[1]))) {
          const rows = tables[t[1]];
          for (const op of patch.rows) {
            const at = rows.findIndex((r) => r && r.__RowId === op.key);
            if (op.op === "add" && at < 0) {
              const from = op.from !== undefined ? rows.find((r) => r && r.__RowId === op.from) : null;
              if (op.from !== undefined && !from)
                continue;
              const row = from ? structuredClone(from) : structuredClone(op.value ?? {});
              row.__RowId = op.key;
              if (from && row.ActorName === op.from)
                row.ActorName = op.key;
              for (const [path, v] of Object.entries(op.set ?? {}))
                setPath(row, path, v);
              rows.push(row);
            } else if (op.op === "set" && at >= 0)
              setPath(rows[at], op.path, op.value);
            else if (op.op === "remove" && at >= 0)
              rows.splice(at, 1);
          }
        }
        const m = /^Mals\/([A-Za-z]{4})\.Product\./.exec(patch.target ?? "");
        if (m && Array.isArray(patch.texts) && typeof patch.file === "string") {
          const archive = Object.hasOwn(texts, m[1]) ? texts[m[1]] : (texts[m[1]] = {});
          if (!Object.hasOwn(archive, patch.file))
            put(archive, patch.file, {});
          const file = archive[patch.file];
          for (const op of patch.texts)
            if (op.op === "remove")
              delete file[op.label];
            else if (typeof op.text === "string")
              put(file, op.label, op.text);
        }
      }
    return { tables, texts };
  }

  row(what, table, key, outputs = []) {
    if (!TABLE_NAME.test(table))
      throw new ApiError("ArgumentError", `${what}: a table's name is 1 to 64 letters and digits, as ActorInfo`);
    if (typeof key !== "string" || key.length < 1 || Buffer.byteLength(key) > LABEL_MAX || key.includes("\0"))
      throw new ApiError("ArgumentError", `${what}: a row's key is 1 to ${LABEL_MAX} bytes of text`);
    const rows = own(this._merged(outputs).tables, table);
    if (!Array.isArray(rows))
      throw new ApiError("UnknownNameError", `${what}: no table ${JSON.stringify(table)} in this game (RSDB/)`,
        { list: "tables", value: table });
    const row = rows.find((r) => r && r.__RowId === key);
    return row === undefined ? null : structuredClone(row);
  }

  text(what, file, label, options, outputs = []) {
    if (!messageFileOk(file))
      throw new ApiError("ArgumentError", `${what}: a message file is its path in the text archive, as `
        + "ActorMsg/Enemy.msbt (letters, digits, _ - . and /)");
    if (typeof label !== "string" || label.length < 1 || Buffer.byteLength(label) > LABEL_MAX || label.includes("\0"))
      throw new ApiError("ArgumentError", `${what}: a label is 1 to ${LABEL_MAX} bytes of text`);
    const archive = this._archive(what, options, this._merged(outputs).texts);
    return own(own(archive, file), label) ?? null;
  }

  // An actor's component: the test's values (contentData's components, by the reference with or without "Ref"); a mod's
  // new actor's are those of the actor it copies with its content stage's changes made (packs/<name>.txt's components)
  component(what, actor, name, outputs = []) {
    if (typeof actor !== "string" || !GAME_NAME.test(actor))
      throw new ApiError("ArgumentError", `${what}: an actor's name is 1 to 63 letters, digits and _, as Enemy_Octorok`);
    if (typeof name !== "string" || !/^[A-Za-z0-9]{1,71}$/.test(name))
      throw new ApiError("ArgumentError", `${what}: a component is named by its reference, letters and digits: Life, DropRef`);
    const find = (a, depth) => {
      const mine = own(this.components, a);
      const hit = mine && (own(mine, name) ?? (name.endsWith("Ref") ? undefined : own(mine, name + "Ref")));
      if (hit !== undefined)
        return structuredClone(hit);
      if (depth > 8)
        return null;
      for (const out of outputs) {
        const spec = own(out, `packs/${a}.txt`);
        if (typeof spec !== "string")
          continue;
        const from = /^from (.+)$/m.exec(spec)?.[1];
        const base = from ? find(from, depth + 1) : null;
        if (base === null)
          return null;
        for (const ref of [name, name + "Ref"]) {
          const patch = own(out, `packs/${a}/${ref}.json`);
          for (const op of patch?.ops ?? [])
            setPath(base, op.path, op.value);
        }
        return base;
      }
      return null;
    };
    return find(actor, 0);
  }

  // A map's placements: the test's (contentData's placements), with the mods' own content.place placements of that map
  // (their place patches in outputs, added to the map's file as host/mod_patch.c apply_place adds them) and content.change's
  // changes, in load order; the Dynamic file's first, then the Static's, as the host's reader reads them; filtered by a
  // parameter's key and an actor as it does
  placements(what, map, options, outputs = []) {
    if (typeof map !== "string" || !GAME_NAME.test(map))
      throw new ApiError("ArgumentError", `${what}: a map's name is 1 to 63 letters, digits and _, as state().map names it: KokiriForest_Child`);
    const param = options?.param;
    if (param !== undefined && (typeof param !== "string" || !/^[A-Za-z0-9_]{1,64}$/.test(param)))
      throw new ApiError("ArgumentError", `${what}: a parameter's key is 1 to 64 letters, digits and _, as Drop__DropActor`);
    const actor = options?.actor;
    if (actor !== undefined && (typeof actor !== "string" || !/^[A-Za-z0-9_]{1,63}$/.test(actor)))
      throw new ApiError("ArgumentError", `${what}: an actor's name is 1 to 63 letters, digits and _, as Obj_TreasureBox`);
    const list = own(this.placed, map);
    if (!Array.isArray(list))
      return null;
    // (the mods' placements and changes of them, as the layers serve the map's files after them: the place and change
    //  patches; an add of a hash the file has already is not applied, as the host's is not)
    const now = structuredClone(list);
    for (const out of outputs)
      for (const [rel, patch] of Object.entries(out ?? {})) {
        if (!Array.isArray(patch?.placements))
          continue;
        const file = MAP_FILE.exec(patch.target ?? "");
        if (rel.startsWith("patches/place-") && file && file[1] === map) {
          for (const op of patch.placements) {
            const v = op?.value;
            if (op?.op !== "add" || typeof op.hash !== "string" || !isObject(v) || typeof v.Gyaml !== "string"
                || now.some((x) => x.file === patch.target && "0x" + x.id === op.hash))
              continue;
            now.push({ id: op.hash.slice(2).padStart(16, "0"), actor: v.Gyaml, layer: file[2].toLowerCase(), file: patch.target,
              ...(typeof v.Name === "string" ? { name: v.Name } : {}), position: structuredClone(v.Translate ?? [0, 0, 0]),
              params: structuredClone(isObject(v.Dynamic) ? v.Dynamic : {}) });
          }
          continue;
        }
        if (!rel.startsWith("patches/change-"))
          continue;
        for (const op of patch.placements) {
          const p = now.find((x) => x.file === patch.target && "0x" + x.id === op.hash);
          if (!p)
            continue;
          if (op.path === "Gyaml")
            p.actor = op.value;
          else if (op.path.startsWith("Dynamic/") && Object.hasOwn(p.params ?? {}, op.path.slice(8)))
            p.params[op.path.slice(8)] = op.value;
        }
      }
    const layered = [...now.filter((p) => p.layer !== "static"), ...now.filter((p) => p.layer === "static")];
    return layered.filter((p) => (param === undefined || Object.hasOwn(p.params ?? {}, param)) && (actor === undefined || p.actor === actor));
  }

  actorName(what, actor, options, outputs = []) {
    if (typeof actor !== "string" || actor.length < 1 || Buffer.byteLength(actor) > 63 || actor.includes("\0"))
      throw new ApiError("ArgumentError", `${what}: an actor's name is 1 to 63 bytes, as Enemy_Octorok`);
    const archive = this._archive(what, options, this._merged(outputs).texts);
    for (const f of NAME_FILES) {
      const t = own(own(archive, f), actor + "_Name");
      if (t !== undefined)
        return t;
    }
    return null;
  }
}
