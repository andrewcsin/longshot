// `longshot mod data`: the player's own game's names as JSON, made on their PC and never uploaded, for a mod author
// reading the docs (the launcher's Game data page shows it beside the build's own pages). Nothing in the SDK lists the
// game's names: they are the game's data, and a page of them is never committed (CONTRIBUTING's rule). Each player's game
// lists its own instead, here.
//
// It reads <game>/romfs/ as the build unpacked it, the game's files as they ship (no mod's), with the readers
// content.read uses (host/modtool/natives.c over host/mod_read.c: tables, flag list, message files; the SARC walk; the
// sound archives' table) and the game's zstd dictionaries (Pack/ZsDic.pack.zs, as host/zs.c). It writes nowhere but
// --out, fetches nothing, and prints no name to the log: the summary is the lists' counts.
//
// The JSON (docs/modding/tools.md#data): {"data": 1, "notice", "longshot", "made", "game": {"language", "languages"},
// "lists": {name: [rows]}}, each row an object with a "name", each list sorted by name (then file, then kind), so two
// runs of one game give the same lists. A list the game has nothing for is empty.
import fs from "node:fs";
import path from "node:path";
import host from "./host.js";
import { GAME_DATA_NOTICE } from "./game-data-mark.js";

/** The JSON's shape (its "data"): a row's new key or a new list is not a new shape */
export const DATA_SHAPE = 1;
/** The lists, in the order they are written */
export const LISTS = ["actors", "maps", "items", "flags", "songs", "sounds", "messages", "models", "textures", "tables"];

export class DataError extends Error {
  constructor(message, code = 1) {
    super(message);
    this.code = code;
  }
}

// ---- the RomFS's files ----

const u32 = (b, o) => (b[o] | b[o + 1] << 8 | b[o + 2] << 16 | b[o + 3] << 24) >>> 0;
const ZSTD_MAGIC = 0xFD2FB528, DICT_MAGIC = 0xEC30A437;

/** The dictionary id a zstd frame names (its header's), 0 none */
function frameDict(z) {
  if (z.length < 6 || u32(z, 0) !== ZSTD_MAGIC)
    return 0;
  const fhd = z[4], size = [0, 1, 2, 4][fhd & 3], at = 5 + ((fhd >> 5) & 1 ? 0 : 1);
  if (!size || z.length < at + size)
    return 0;
  let id = 0;
  for (let i = size - 1; i >= 0; i--)
    id = id * 256 + z[at + i];
  return id;
}

/** The RomFS folder's reader: read(rel) its bytes (a .zs file decompressed, with the game's dictionary its frame names),
 *  list(dir) its files under dir (relative to the RomFS, "/"), sorted */
function romfsOf(R, romfs) {
  let dicts = null;
  const read = (rel) => {
    let z;
    try {
      z = new Uint8Array(fs.readFileSync(path.join(romfs, ...rel.split("/"))));
    } catch (e) {
      throw new DataError(`${rel}: it cannot be read (${e.code ?? e.message})`);
    }
    if (!rel.endsWith(".zs"))
      return z;
    const id = frameDict(z);
    let dict = null;
    if (id) {
      dicts ??= dictionaries();
      dict = dicts.get(id) ?? null;
      if (!dict)
        throw new DataError(`${rel}: made with the game's zstd dictionary ${id}, which Pack/ZsDic.pack.zs does not have`);
    }
    try {
      return new Uint8Array(R.zstd(z, dict));
    } catch (e) {
      throw new DataError(`${rel}: it does not decompress (${e.message})`);
    }
  };
  const dictionaries = () => {
    const out = new Map();
    if (!fs.existsSync(path.join(romfs, "Pack", "ZsDic.pack.zs")))
      return out;
    for (const [, data] of R.sarc(read("Pack/ZsDic.pack.zs"))) {
      const d = new Uint8Array(data);
      if (d.length >= 8 && u32(d, 0) === DICT_MAGIC)
        out.set(u32(d, 4), d);
    }
    return out;
  };
  const list = (dir) => {
    const out = [];
    const walk = (rel) => {
      let ents;
      try {
        ents = fs.readdirSync(path.join(romfs, ...rel.split("/")), { withFileTypes: true });
      } catch {
        return;
      }
      for (const ent of ents) {
        const r = `${rel}/${ent.name}`;
        if (ent.isDirectory())
          walk(r);
        else if (ent.isFile())
          out.push(r);
      }
    };
    walk(dir);
    return out.sort(ordinal);
  };
  const dirs = (dir) => {
    try {
      return fs.readdirSync(path.join(romfs, ...dir.split("/")), { withFileTypes: true }).filter((e) => e.isDirectory())
        .map((e) => e.name).sort(ordinal);
    } catch {
      return [];
    }
  };
  return { read, list, dirs };
}

const ordinal = (a, b) => (a < b ? -1 : a > b ? 1 : 0);
const byName = (x, y) => ordinal(String(x.name), String(y.name)) || ordinal(x.file ?? "", y.file ?? "")
  || ordinal(x.kind ?? "", y.kind ?? "");
const base = (rel) => rel.slice(rel.lastIndexOf("/") + 1);

/** The newest file of each name in files ("<name>.Product.<n>.<rest>"): {name: rel}, as content.read takes them */
function newest(files, rest) {
  const out = {}, num = {};
  for (const rel of files) {
    const m = /^([A-Za-z0-9]+)\.Product\.(\d+)\.(.+)$/.exec(base(rel));
    if (!m || m[3] !== rest)
      continue;
    const n = Number(m[2]);
    if (!(m[1] in out) || n > num[m[1]] || (n === num[m[1]] && ordinal(rel, out[m[1]]) > 0))
      out[m[1]] = rel, num[m[1]] = n;
  }
  return out;
}

/** A BYML document's root count (an array's rows), null when it has none */
function rootCount(b) {
  if (b.length < 16 || !((b[0] === 0x42 && b[1] === 0x59) || (b[0] === 0x59 && b[1] === 0x42)))
    return null;
  const be = b[0] === 0x42;
  const rd = (o, n) => {
    let v = 0;
    for (let i = 0; i < n; i++)
      v = v * 256 + b[o + (be ? i : n - 1 - i)];
    return v;
  };
  const root = rd(12, 4);
  return root && root + 4 <= b.length && (b[root] === 0xC0 || b[root] === 0xC1) ? rd(root + 1, 3) : null;
}

// ---- the language ----

/** The game's own language (host/nn_applet.c's): HOS_LANGUAGE, else language.txt's first line that is not blank or a
 *  comment, else en-US */
function gameLanguage(R, folder, env) {
  if (env.HOS_LANGUAGE && R.archiveCode(env.HOS_LANGUAGE.trim()))
    return env.HOS_LANGUAGE.trim();
  let text = "";
  try {
    text = fs.readFileSync(path.join(folder, "language.txt"), "utf8");
  } catch {
    return "en-US";
  }
  for (const line of text.replace(/^﻿/, "").split(/\r?\n/)) {
    const t = line.trim();
    if (!t || t.startsWith("#"))
      continue;
    const code = t.split(/\s/)[0];
    if (R.archiveCode(code))
      return code;
  }
  return "en-US";
}

// ---- the lists ----

const FLAG_KINDS = { Bool: "bool", Int: "int", UInt: "uint", Enum: "enum", Float: "float", String64: "string" };
const AGES = ["Child", "Adult"];
const NAME_FILES = ["ActorMsg/PouchContent.msbt", "ActorMsg/Enemy.msbt", "ActorMsg/Npc.msbt"];   // (read.actorName's)
const LOCATION_FILE = "LocationMsg/Location.msbt";   // (read.mapName's: place names by a map's or a folder's name)
const big = (v) => {
  try {
    return typeof v === "bigint" ? v : BigInt(v);
  } catch {
    return null;
  }
};

/** The lists asked for, of the RomFS romfs: {game, lists} */
export function gameData({ R, romfs, folder, lists = LISTS, language = null, env = process.env }) {
  const fsr = romfsOf(R, romfs);
  const rsdb = newest(fsr.list("RSDB"), "rstbl.byml.zs");
  const mals = newest(fsr.list("Mals"), "sarc.zs");
  const languages = Object.keys(mals).sort(ordinal);
  const lang = language ?? gameLanguage(R, folder, env);
  const code = R.archiveCode(lang);
  if (!code)
    throw new DataError(`--language ${lang}: no language the game has (an archive's code such as USen, or a language `
      + "such as en-GB)", 2);
  const want = new Set(lists);
  const needTexts = ["actors", "items", "songs", "messages"].some((l) => want.has(l));
  if (needTexts && !mals[code])
    throw new DataError(`no text archive of the language ${lang} (${code}) in this game's Mals/ (it has `
      + `${languages.join(", ") || "none"})`);

  // (the texts: the archive's message files, each read when first asked)
  let members = null;
  const msbts = new Map();
  const texts = (file) => {
    if (!members)
      members = new Map(mals[code] ? R.sarc(fsr.read(mals[code])) : []);
    if (!msbts.has(file)) {
      const data = members.get(file);
      let m = null;
      if (data)
        try {
          m = new Map(R.msbt(data));
        } catch (e) {
          throw new DataError(`${mals[code]}: ${file}: ${e.message}`);
        }
      msbts.set(file, m);
    }
    return msbts.get(file);
  };
  const actorName = (actor) => {
    for (const f of NAME_FILES) {
      const t = texts(f)?.get(`${actor}_Name`);
      if (t !== undefined)
        return t;
    }
    return undefined;
  };
  const tables = new Map();
  const table = (name) => {
    if (!tables.has(name)) {
      if (!rsdb[name])
        throw new DataError(`this game's RSDB/ has no ${name} table`);
      let rows;
      try {
        rows = JSON.parse(R.byml(fsr.read(rsdb[name])));
      } catch (e) {
        throw new DataError(`${rsdb[name]}: ${e.message}`);
      }
      if (!Array.isArray(rows))
        throw new DataError(`${rsdb[name]}: not a table (its root is no array of rows)`);
      tables.set(name, rows.filter((r) => r && typeof r === "object" && typeof r.__RowId === "string"));
    }
    return tables.get(name);
  };
  // (a map's place name, as content.read.mapName finds it, host/modapi/content_read.c map_name: its name's label without
  //  its tails in the Location file, else its folder's)
  const placeName = (map, folder) => {
    const names = texts(LOCATION_FILE);
    const stem = map.replace(/_MQ$/, "").replace(/_Alternative$/, "").replace(/_(Child|Adult)$/, "");
    return (stem ? names?.get(stem) : undefined) ?? names?.get(folder);
  };
  const withName = (row, actor) => {
    const t = actorName(actor);
    if (t !== undefined)
      row.displayName = t;
    return row;
  };

  const make = {
    actors() {
      const info = new Map(table("ActorInfo").map((r) => [r.__RowId, r]));
      const names = new Set([...info.keys(), ...(rsdb.GameActorInfo ? table("GameActorInfo").map((r) => r.__RowId) : [])]);
      return [...names].map((name) => {
        const row = withName({ name, category: name.split("_")[0] }, name);
        const r = info.get(name);
        if (r && typeof r.ModelProjectName === "string" && r.ModelProjectName)
          row.model = r.ModelProjectName + (typeof r.FmdbName === "string" && r.FmdbName ? `.${r.FmdbName}` : "");
        return row;
      });
    },
    maps() {
      const out = [];
      for (const folder of fsr.dirs("Banc")) {
        const stems = new Map();
        for (const rel of fsr.list(`Banc/${folder}`)) {
          const m = /^(.+)_(Dynamic|Static)\.bcett\.byml\.zs$/.exec(base(rel));
          if (m && rel === `Banc/${folder}/${base(rel)}`)
            stems.set(m[1], [...(stems.get(m[1]) ?? []), rel]);
        }
        const ageOf = (stem) => /_(Child|Adult)(?=_|$)/.exec(stem)?.[1] ?? null;
        const plain = (stem) => stem.replace(/_(Child|Adult)(?=_|$)/, "");
        for (const [stem, files] of stems) {
          const ages = new Set([...stems.keys()].filter((s) => plain(s) === plain(stem)).map(ageOf).filter(Boolean));
          const row = { name: stem, folder };
          const place = placeName(stem, folder);
          if (place !== undefined)
            row.displayName = place;
          out.push({ ...row, versions: AGES.filter((a) => ages.has(a)), files: files.sort(ordinal) });
        }
      }
      return out;
    },
    items() {
      return table("PouchActorInfo").map((r) => {
        const row = withName({ name: r.__RowId }, r.__RowId);
        if (r.PouchCategory !== undefined)
          row.pouch = r.PouchCategory;
        return row;
      });
    },
    flags() {
      const rel = newest(fsr.list("GameData"), "byml.zs").GameDataList;
      if (!rel)
        return [];
      let doc;
      try {
        doc = JSON.parse(R.byml(fsr.read(rel)));
      } catch (e) {
        throw new DataError(`${rel}: ${e.message}`);
      }
      const out = [];
      for (const [list, entries] of Object.entries(doc?.Data ?? {})) {
        if (!Array.isArray(entries))
          continue;
        for (const e of entries) {
          const h = e && typeof e === "object" ? big(e.Hash) : null;
          if (h === null || h < 0n)
            continue;
          const row = { name: "0x" + h.toString(16).padStart(h > 0xFFFFFFFFn ? 16 : 8, "0"), kind: FLAG_KINDS[list] ?? list };
          if (e.DefaultValue !== undefined)
            row.default = e.DefaultValue;
          if (Array.isArray(e.RawValues)) {   // (an enum: its names, its default by name)
            row.values = e.RawValues;
            const at = Array.isArray(e.Values) ? e.Values.findIndex((v) => big(v) !== null && big(v) === big(e.DefaultValue)) : -1;
            if (at >= 0 && at < e.RawValues.length)
              row.default = e.RawValues[at];
          }
          if (typeof e.SaveFileIndex === "number")
            row.saved = e.SaveFileIndex >= 0;
          out.push(row);
        }
      }
      return out;
    },
    songs() {
      const out = [];
      for (const rel of [...fsr.list("Sound"), ...fsr.list("Voice")])
        if (/^BGM_.*\.bwav$/.test(base(rel)))
          out.push({ name: base(rel).slice(0, -5), kind: "bgm", file: rel });
      const actors = new Set([...table("ActorInfo"), ...(rsdb.PouchActorInfo ? table("PouchActorInfo") : [])]
        .map((r) => r.__RowId).filter((n) => n.startsWith("Item_Melody_")));
      for (const name of actors)
        out.push(withName({ name, kind: "ocarina" }, name));
      return out;
    },
    sounds() {
      const out = [];
      for (const rel of [...fsr.list("Sound"), ...fsr.list("Voice")]) {
        if (rel.endsWith(".bwav"))
          out.push({ name: base(rel).slice(0, -5), file: rel });
        else if (rel.endsWith(".bars.zs")) {
          let names;
          try {
            names = R.bars(fsr.read(rel));
          } catch {
            continue;   // (not a sound archive of this shape: nothing of it listed)
          }
          for (const name of new Set(names))
            out.push({ name, file: rel });
        }
      }
      return out;
    },
    messages() {
      texts(NAME_FILES[0]);   // (the archive read)
      const out = [];
      for (const file of [...members.keys()].filter((f) => f.endsWith(".msbt")).sort(ordinal))
        for (const [name, text] of texts(file) ?? [])
          out.push({ file, name, text });
      return out;
    },
    models: () => fsr.list("Model").filter((r) => r.endsWith(".bfres.zs")).map((file) => ({ name: base(file).slice(0, -9), file })),
    textures: () => fsr.list("Tex").filter((r) => r.endsWith(".bntx.zs")).map((file) => ({ name: base(file).slice(0, -8), file })),
    tables: () => Object.entries(rsdb).map(([name, file]) => ({ name, rows: rootCount(fsr.read(file)), file })),
  };
  const out = {};
  for (const l of LISTS)
    if (want.has(l))
      out[l] = make[l]().sort(byName);
  return { game: { language: code, languages }, lists: out };
}

// ---- the command ----

/** The JSON's text in parts: its head, each list, its end (written one after the other, so no one string holds it all) */
export function* jsonParts({ version, made, game, lists }) {
  const head = { data: DATA_SHAPE, notice: GAME_DATA_NOTICE, longshot: version ?? null, made, game };
  yield JSON.stringify(head).slice(0, -1) + ',"lists":{';
  let first = true;
  for (const [name, rows] of Object.entries(lists)) {
    yield `${first ? "" : ","}\n${JSON.stringify(name)}:${JSON.stringify(rows)}`;
    first = false;
  }
  yield "\n}}\n";
}

/** `longshot mod data`: o its options ({json, out, lists, language}), g the game ({folder}); the exit code */
export function dataCommand(o, g, { say, version }) {
  const R = host.gameData;
  if (!R)
    throw new DataError("longshot mod data runs in the game exe (bin/longshot mod data, or longshot-mod data with a game "
      + "found): it reads the game's files with the game's own readers");
  let lists = LISTS;
  if (o.lists !== undefined) {
    lists = o.lists.split(",").map((s) => s.trim()).filter(Boolean);
    const bad = lists.filter((l) => !LISTS.includes(l));
    if (!lists.length || bad.length)
      throw new DataError(`--lists ${o.lists}: the lists are ${LISTS.join(", ")}`, 2);
  }
  const romfs = path.join(g.folder, "romfs");
  if (!fs.existsSync(romfs) || !fs.statSync(romfs).isDirectory())
    throw new DataError(`${romfs} is missing: build the game again (its build unpacks the game's files there)`, 3);
  const { game, lists: made } = gameData({ R, romfs, folder: g.folder, lists, language: o.language ?? null });
  const parts = { version, made: new Date().toISOString().replace(/\.\d+Z$/, "Z"), game, lists: made };
  if (o.out) {
    const target = path.resolve(o.out), tmp = target + ".new";
    try {
      let first = true;
      for (const part of jsonParts(parts)) {
        if (first)
          fs.writeFileSync(tmp, part);
        else
          fs.appendFileSync(tmp, part);
        first = false;
      }
      fs.renameSync(tmp, target);
    } catch (e) {
      try {
        fs.unlinkSync(tmp);
      } catch { /* (none) */ }
      throw new DataError(`${target}: it cannot be written (${e.code ?? e.message})`);
    }
  } else if (o.json) {
    for (const part of jsonParts(parts))
      process.stdout.write(part);
    return 0;
  }
  for (const [name, rows] of Object.entries(made))
    say(`${name}: ${rows.length}`);
  say(o.out ? `written to ${path.resolve(o.out)}: your own game's names, for you alone (never commit or share the file)`
    : "the names themselves: --json, or --out FILE (your own game's, for you alone: never commit or share them)");
  return 0;
}
