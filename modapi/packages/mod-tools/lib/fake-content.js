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

export const CONTENT_MODULES = new Set(["longshot", "longshot/log", "longshot/content"]);
const ID_MAX = 24;
const NAME_MAX = 64;
const DECLS_MAX = 1024;
const DEF_MAX = 65536;
const TABLES = ["ActorInfo", "GameActorInfo", "PouchActorInfo"];
const GAME_NAME = /^[A-Za-z0-9_]{1,63}$/;
const ID = /^[A-Za-z][A-Za-z0-9]*$/;

/** The fake RomFS a test gives: the files the outputs name, and the actors and maps that would take them. */
export const DEFAULT_ROMFS = {
  mals: ["Mals/USen.Product.100.sarc.zs"],
  tables: { ActorInfo: "RSDB/ActorInfo.Product.100.rstbl.byml.zs", GameActorInfo: "RSDB/GameActorInfo.Product.100.rstbl.byml.zs",
    PouchActorInfo: "RSDB/PouchActorInfo.Product.100.rstbl.byml.zs" },
  actors: null,   // (null: every actor copied is taken to have a pack; a list: only those)
  maps: null,     // (null: every map; a list of map files, "Banc/<map>/<map>_Child_Dynamic.bcett.byml.zs")
};

// ---- names (mod_content.c's) ----
const enc = new TextEncoder();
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
    if (!["item", "actor", "model", "place", "text"].includes(kind))
      throw new Error(`"${kind}" is not a kind of content`);
    if (this.decls.length >= DECLS_MAX)
      throw new Error(`a mod declares at most ${DECLS_MAX} things`);
    if (bytes(JSON.stringify(def)) > DEF_MAX)
      throw new Error(`a declaration is at most ${DEF_MAX} bytes as JSON`);
    if (!isObject(def))
      throw new Error("a declaration is an object");
    const id = def.id;
    if (kind !== "text" && (typeof id !== "string" || !ID.test(id) || id.length > ID_MAX))
      throw new Error(`"id" is the mod's own name for it: a letter, then letters and digits, at most ${ID_MAX}`);
    for (const d of this.decls)
      if (kind !== "text" && d.kind !== "text" && d.id === id
          && ((["item", "actor"].includes(d.kind) && ["item", "actor"].includes(kind)) || d.kind === kind))
        throw new Error(`the id "${id}" is this mod's ${d.kind} already`);
    const name = kind === "item" || kind === "actor" ? this._actor(def, kind === "item")
      : kind === "model" ? this._model(def) : kind === "place" ? this._place(def) : this._text(def);
    this.decls.push({ kind, id: kind === "text" ? "" : id, name, def });
    return name;
  }

  _find(kind, name) {
    return this.decls.find((d) => (kind === null ? ["item", "actor"].includes(d.kind) : d.kind === kind) && d.name === name);
  }

  _actor(d, item) {
    const what = item ? "an item" : "an actor";
    only(d, item ? ["id", "from", "params", "rows", "model", "name", "description", "getMessage", "pouch"]
      : ["id", "from", "params", "rows", "model"], what);
    if (typeof d.from !== "string" || !GAME_NAME.test(d.from))
      throw new Error(`${what}'s "from" names the actor it copies (letters, digits and _)`);
    if (d.model !== undefined && (typeof d.model !== "string" || !this._find("model", d.model)))
      throw new Error(`${what}'s "model" is a model's name that content.model gave, declared before it`);
    const us = d.from.indexOf("_");
    const cat = us > 0 ? d.from.slice(0, us) : "Mod";
    if (bytes(cat) + 1 + 9 + 1 + bytes(d.id) >= NAME_MAX)
      throw new Error(`${what}'s name would be over 63 bytes: a shorter id (the actor it copies starts "${cat}_")`);
    if (d.params !== undefined && !isObject(d.params))
      throw new Error(`${what}'s "params" is an object of components`);
    for (const [k, v] of Object.entries(d.params ?? {})) {
      if (!GAME_NAME.test(k) || k.includes("_"))
        throw new Error(`${what}'s params: "${k.slice(0, 40)}" is no component's reference (PouchContentRef)`);
      pathsOk(v, `${what}'s params.${k.slice(0, 40)}`);
    }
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

  _model(d) {
    only(d, ["id", "file", "textures"], "a model");
    if (!fileOk(d.file) || !d.file.endsWith(".bfres.zs"))
      throw new Error("a model's \"file\" is its .bfres.zs file in the mod's folder (\"models/x.bfres.zs\")");
    if (d.textures !== undefined && (!Array.isArray(d.textures) || d.textures.length > 64))
      throw new Error("a model's \"textures\" is a list of at most 64 files");
    for (const t of d.textures ?? []) {
      if (!fileOk(t) || !t.endsWith(".bntx.zs"))
        throw new Error("a model's textures are .bntx.zs files in the mod's folder");
      const leaf = t.split("/").at(-1);
      if (!leaf.startsWith(this.word + "_"))
        throw new Error(`a model's texture file is named ${this.word}_<name>.bntx.zs, so it is no game texture and no other `
          + `mod's ("${leaf.slice(0, 60)}")`);
    }
    return `${this.word}_${d.id}`;
  }

  static placeFiles(d) {
    const layer = d.layer === "static" ? "Static" : "Dynamic";
    const child = d.age !== "adult", adult = d.age !== "child";
    return [child && `Banc/${d.map}/${d.map}_Child_${layer}.bcett.byml.zs`, adult && `Banc/${d.map}/${d.map}_Adult_${layer}.bcett.byml.zs`]
      .filter(Boolean);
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
        const model = d.def.model;
        if (over !== undefined || (model && table === "ActorInfo"))
          op.set = { ...(over ?? {}), ...(model && table === "ActorInfo" ? { ModelProjectName: model, FmdbName: model } : {}) };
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
    for (const d of actors) {
      let spec = `longshot content pack 1\nname ${d.name}\nfrom ${d.def.from}\n`;
      const model = d.def.model;
      for (const [k, v] of Object.entries(d.def.params ?? {})) {
        const ref = k.endsWith("Ref") ? k : k + "Ref";
        if (model && ref === "ModelInfoRef")
          continue;
        spec += `component ${ref} packs/${d.name}/${ref}.json\n`;
        const ops = Object.entries(v).map(([p, value]) => ({ op: "set", path: p, value }));
        if (ops.length)
          out[`packs/${d.name}/${ref}.json`] = { target: "component", ops };
      }
      if (model) {
        spec += `component ModelInfoRef packs/${d.name}/ModelInfoRef.json\nmodel ${model} ${model}\n`;
        const mi = d.def.params?.ModelInfoRef ?? d.def.params?.ModelInfo ?? {};
        out[`packs/${d.name}/ModelInfoRef.json`] = { target: "component", ops: [
          { op: "set", path: "ModelProjectName", value: model }, { op: "set", path: "FmdbName", value: model },
          ...Object.entries(mi).map(([p, value]) => ({ op: "set", path: p, value }))] };
      }
      out[`packs/${d.name}.txt`] = spec;
    }
    for (const d of this.decls)
      if (d.kind === "model") {
        out[`romfs/Model/${d.name}.${d.name}.bfres.zs`] = { from: d.def.file };
        for (const t of d.def.textures ?? [])
          out[`romfs/Tex/${t.split("/").at(-1)}`] = { from: t };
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
    const load = (file) => {
      if (!modules.has(file))
        modules.set(file, new vm.SourceTextModule(fs.readFileSync(file, "utf8"), { context, identifier: pathToFileURL(file).href }));
      return modules.get(file);
    };
    const linker = async (specifier, referencing) => {
      if (specifier === "longshot" || specifier.startsWith("longshot/")) {
        if (!CONTENT_MODULES.has(specifier))
          throw new Error(`import "${specifier}" in the content module: it runs before the game, with no game API; it `
            + "imports \"longshot\", \"longshot/log\", \"longshot/content\" and its mod's own files (spec 6.2)");
        const obj = realm.modules[specifier];
        const names = Object.keys(obj);
        return new vm.SyntheticModule([...names, "default"], function init() {
          for (const name of names)
            this.setExport(name, obj[name]);
          this.setExport("default", obj);
        }, { context, identifier: `longshot:${specifier}` });
      }
      if (!specifier.startsWith("./") && !specifier.startsWith("../"))
        throw new Error(`import "${specifier}" in the content module: it imports the API's three modules and its mod's own files`);
      return load(inside(this.modDir, path.join(path.dirname(fileURLToPath(referencing.identifier)), specifier)));
    };
    const entry = load(inside(this.modDir, path.join(this.modDir, this.manifest.content)));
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
