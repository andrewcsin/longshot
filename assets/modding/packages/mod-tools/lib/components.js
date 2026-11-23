// longshot-mod types --game: the types of the game's actor components, read from the player's own copy of the game on
// their PC, into longshot-components.d.ts (and longshot-components.json, which the fake game checks content.actor's
// `components` against) beside the mod's mod.json. Both are made of the game's files: they are the player's, never
// committed (the examples' .gitignore lists them) and never packed (lib/pack.js leaves them out). docs/modding/content.md
// #component-types.
//
// What it reads (docs/dev/reference/actor-components.md): every Pack/Actor/<name>.pack.zs (a zstd SARC, the dictionary
// "pack.zsdic" of Pack/ZsDic.pack.zs), each pack's Actor/<name>.engine__actor__ActorParam.bgyml's "Components" (a reference
// name to "?<member>"), and each component file a reference names in its pack: its keys and their BYML types, the keys of
// the files it names ("Work/<path>.gyml"), four files down, as paths ("LifeParameters/MaxLife"), merged over every file of
// that component type (an array's elements as "#": any index). The types: one type a component type (its file's type, "LifeParam" of
// "...game__component__LifeParam.bgyml"), and ContentComponents, which longshot/content's `components` takes, augmented
// with each reference (`Life`, `LifeRef`) to its type's paths.
//
// Decompression: Node's own zstd where it has one (22.15 and later), else the zstd command (zstd 1.4 or later).

import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import zlib from "node:zlib";

// ---- SARC ----
/** The members of a SARC archive: Map(name -> Buffer). */
export function readSarc(b) {
  if (b.length < 0x20 || b.toString("latin1", 0, 4) !== "SARC")
    throw new Error("not a SARC archive");
  const le = b.readUInt16LE(6) === 0xfeff;
  const u16 = (o) => (le ? b.readUInt16LE(o) : b.readUInt16BE(o)), u32 = (o) => (le ? b.readUInt32LE(o) : b.readUInt32BE(o));
  const dataAt = u32(0x0c), count = u16(0x1a), names = 0x20 + 16 * count;
  const out = new Map();
  for (let i = 0; i < count; i++) {
    const at = 0x20 + 16 * i, attr = u32(at + 4), lo = u32(at + 8), hi = u32(at + 12);
    if (!(attr >>> 24))
      continue;
    const s = names + 8 + (attr & 0xffffff) * 4, z = b.indexOf(0, s);
    if (z < 0 || dataAt + hi > b.length || lo > hi)
      throw new Error("a SARC member outside the archive");
    out.set(b.toString("utf8", s, z), b.subarray(dataAt + lo, dataAt + hi));
  }
  return out;
}

// ---- BYML (the types are what this needs: { t: "bool" | "int" | ... , v }) ----
/** A BYML document as plain values, each scalar { t, v } so its type is kept; containers as arrays and objects. */
export function readByml(b) {
  const tag = b.toString("latin1", 0, 2);
  if (tag !== "YB" && tag !== "BY")
    throw new Error("not a BYML document");
  const le = tag === "YB";
  const u16 = (o) => (le ? b.readUInt16LE(o) : b.readUInt16BE(o)), u32 = (o) => (le ? b.readUInt32LE(o) : b.readUInt32BE(o));
  const u24 = (o) => (le ? b.readUIntLE(o, 3) : b.readUIntBE(o, 3));
  if (u16(2) < 2 || u16(2) > 7)
    throw new Error("a BYML version this does not read");
  const table = (at) => {
    if (!at)
      return [];
    const n = u24(at + 1), out = [];
    for (let i = 0; i < n; i++) {
      const s = at + u32(at + 4 + 4 * i);
      out.push(b.toString("utf8", s, b.indexOf(0, s)));
    }
    return out;
  };
  const keys = table(u32(4)), strs = table(u32(8));
  let nodes = 0;
  const value = (t, w, depth) => {
    if (++nodes > 1 << 20 || depth > 64)
      throw new Error("a BYML document too large or too deep");
    switch (t) {
    case 0xa0: return { t: "string", v: strs[w] };
    case 0xa1: return { t: "binary", v: null };
    case 0xd0: return { t: "bool", v: !!w };
    case 0xd1: return { t: "int", v: w | 0 };
    case 0xd2: { const f = Buffer.alloc(4); f.writeUInt32LE(w); return { t: "float", v: f.readFloatLE(0) }; }
    case 0xd3: return { t: "uint", v: w >>> 0 };
    case 0xd4: return { t: "int64", v: Number(le ? b.readBigInt64LE(w) : b.readBigInt64BE(w)) };
    case 0xd5: return { t: "uint64", v: Number(le ? b.readBigUInt64LE(w) : b.readBigUInt64BE(w)) };
    case 0xd6: return { t: "double", v: le ? b.readDoubleLE(w) : b.readDoubleBE(w) };
    case 0xff: return { t: "null", v: null };
    default: return container(w, depth + 1);
    }
  };
  const container = (at, depth) => {
    const t = b[at], n = u24(at + 1);
    if (t === 0xc0) {
      const vals = at + 4 + ((n + 3) & ~3), out = [];
      for (let i = 0; i < n; i++)
        out.push(value(b[at + 4 + i], u32(vals + 4 * i), depth));
      return out;
    }
    if (t === 0xc1) {
      const out = {};
      for (let i = 0; i < n; i++)
        out[keys[u24(at + 4 + 8 * i)]] = value(b[at + 7 + 8 * i], u32(at + 8 + 8 * i), depth);
      return out;
    }
    if (t === 0x20 || t === 0x21)
      return { t: "hashmap", v: null };
    throw new Error(`a BYML node of type ${t}`);
  };
  const root = u32(12);
  return root ? container(root, 0) : null;
}

// ---- zstd ----
function zstdTool() {
  const r = spawnSync("zstd", ["--version"], { encoding: "utf8" });
  return r.status === 0;
}
/** Decompresses files[] (paths) with dict (a Buffer, or null): Buffers in their order. */
export function decompress(files, dict) {
  if (typeof zlib.zstdDecompressSync === "function") {
    try {
      return files.map((f) => zlib.zstdDecompressSync(fs.readFileSync(f), dict ? { dictionary: dict } : {}));
    } catch (err) {
      if (!zstdTool())
        throw err;
    }
  }
  if (!zstdTool()) {
    const e = new Error("longshot-mod types --game needs Node 22.15 or later (its zstd) or the zstd command to read the game's "
      + "files");
    e.name = "NoCompilerError";
    throw e;
  }
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-components-"));
  try {
    const args = ["-d", "-q", "-f", "--output-dir-flat", tmp];
    if (dict) {
      fs.writeFileSync(path.join(tmp, "dict"), dict);
      args.push("-D", path.join(tmp, "dict"));
    }
    // (zstd takes a file by its .zst name: each is linked, or copied, as <n>.zst, and comes out as <n>)
    const inDir = path.join(tmp, "in");
    fs.mkdirSync(inDir);
    const out = [];
    for (let i = 0; i < files.length; i += 256) {   // (a command line of 256 files at a time)
      const part = files.slice(i, i + 256).map((f, k) => {
        const p = path.join(inDir, `${i + k}.zst`);
        try {
          fs.symlinkSync(path.resolve(f), p);
        } catch {
          fs.copyFileSync(f, p);
        }
        return p;
      });
      const r = spawnSync("zstd", [...args, ...part], { encoding: "utf8", maxBuffer: 1 << 24 });
      if (r.status !== 0)
        throw new Error(`zstd could not decompress the game's files: ${r.stderr.trim().slice(0, 400)}`);
      for (const p of part) {
        const o = path.join(tmp, path.basename(p, ".zst"));
        out.push(fs.readFileSync(o));
        fs.rmSync(o);
        fs.rmSync(p);
      }
    }
    return out;
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

// ---- the scan ----
/** The RomFS folder of a dump or a runtime: dir itself (it has Pack/), or dir/romfs, or dir/game/romfs. */
export function romfsOf(dir) {
  for (const d of [dir, path.join(dir, "romfs"), path.join(dir, "game", "romfs")])
    if (fs.existsSync(path.join(d, "Pack", "Actor")))
      return d;
  throw new Error(`${dir} has no game RomFS (Pack/Actor/): give the dump's folder or its romfs`);
}

const TYPE_OF = /\.([A-Za-z0-9]+__)*([A-Za-z0-9]+)\.bgyml$/;
/** A component file's type: "Component/LifeParam/X.game__component__LifeParam.bgyml" -> "LifeParam". */
export const typeOfFile = (member) => TYPE_OF.exec(member)?.[2] ?? null;
const memberOfWork = (w) => (typeof w === "string" && w.startsWith("Work/") && w.endsWith(".gyml") ? w.slice(5, -5) + ".bgyml" : null);

// (a path's array index is written "#": the types make it `${number}`, the fake game's check any index)
const FILES = 4, NEST = 6, ELEMENTS = 8;
function merge(into, doc, prefix, depth, members, files = 0) {
  const follow = (w, p) => {   // a file it names: its keys under its path, as content.actor's components go through it
    const sub = memberOfWork(w);
    if (sub && members.has(sub) && files < FILES)
      try {
        merge(into, readByml(members.get(sub)), p, 0, members, files + 1);
      } catch { /* (not a BYML file: left out) */ }
  };
  for (const [k, v] of Object.entries(doc ?? {})) {
    if (k === "$parent")
      continue;
    const p = prefix ? `${prefix}/${k}` : k;
    if (Array.isArray(v)) {
      const el = v.find((x) => x && typeof x === "object" && "t" in x);
      const t = el ? el.t : v.length && typeof v[0] === "object" ? "object" : "unknown";
      (into[p] ??= new Set()).add(`${t}[]`);
      for (const x of v.slice(0, ELEMENTS)) {
        if (x && typeof x === "object" && !("t" in x) && !Array.isArray(x) && depth < NEST)
          merge(into, x, `${p}/#`, depth + 1, members, files);
        else if (x && x.t === "string")
          follow(x.v, `${p}/#`);
      }
    } else if (v && typeof v === "object" && !("t" in v)) {
      if (depth < NEST)
        merge(into, v, p, depth + 1, members, files);
      else
        (into[p] ??= new Set()).add("object");
    } else {
      (into[p] ??= new Set()).add(v.t);
      if (v.t === "string")
        follow(v.v, p);
    }
  }
}

/**
 * The component types of a game RomFS: { refs: { reference: type }, types: { type: { path: [BYML types] } }, actors }.
 * @param {string} romfs the RomFS folder
 * @param {{ limit?: number }} options limit: at most this many packs (a quick look)
 */
export function scanComponents(romfs, { limit = Infinity } = {}) {
  const dictPack = path.join(romfs, "Pack", "ZsDic.pack.zs");
  let dict = null;
  if (fs.existsSync(dictPack)) {
    const dicts = readSarc(decompress([dictPack], null)[0]);
    dict = dicts.get("pack.zsdic") ?? null;
  }
  const dir = path.join(romfs, "Pack", "Actor");
  const files = fs.readdirSync(dir).filter((f) => f.endsWith(".pack.zs")).sort().slice(0, limit).map((f) => path.join(dir, f));
  const refs = {}, types = {};
  let actors = 0;
  for (let i = 0; i < files.length; i += 512) {
    const part = files.slice(i, i + 512);
    const packs = decompress(part, dict);
    part.forEach((f, k) => {
      let members;
      try {
        members = readSarc(packs[k]);
      } catch {
        return;
      }
      for (const [m, bytes] of members) {
        if (!m.startsWith("Actor/") || !m.endsWith(".engine__actor__ActorParam.bgyml"))
          continue;
        let ap;
        try {
          ap = readByml(bytes);
        } catch {
          continue;
        }
        actors++;
        for (const [ref, v] of Object.entries(ap?.Components ?? {})) {
          if (!v || v.t !== "string" || !v.v)
            continue;
          const member = v.v.startsWith("?") ? v.v.slice(1) : v.v;
          const type = typeOfFile(member);
          if (!type)
            continue;
          (refs[ref] ??= new Set()).add(type);
          if (!members.has(member))
            continue;
          try {
            merge(types[type] ??= {}, readByml(members.get(member)), "", 0, members);
          } catch { /* (not a BYML file) */ }
        }
      }
    });
  }
  const plain = (o) => Object.fromEntries(Object.entries(o).sort(([a], [b]) => (a < b ? -1 : 1)).map(([k, v]) => [k, [...v].sort()]));
  return {
    refs: Object.fromEntries(Object.entries(refs).sort().map(([r, s]) => [r, [...s].sort()])),
    types: Object.fromEntries(Object.entries(types).sort().map(([t, p]) => [t, plain(p)])),
    actors,
  };
}

// ---- the files ----
const NUM = "number | ContentRelative";
const TS = { bool: "boolean", int: NUM, uint: NUM, float: NUM, double: NUM, int64: NUM, uint64: NUM, string: "string",
  null: "null" };
const ELEM = { bool: "boolean", string: "string" };
const tsOf = (ts) => [...new Set(ts.map((t) => (t.endsWith("[]") ? `readonly (${ELEM[t.slice(0, -2)] ?? "Value"})[]`
  : TS[t] ?? "Value")))].join(" | ");
const ident = (s) => s.replace(/[^A-Za-z0-9_]/g, "_");

/** longshot-components.d.ts's text for a scan's result. */
export function componentTypes(scan) {
  let out = "// Written by `longshot-mod types --game` from the game's files on this PC: the player's own copy of the game.\n"
    + "// Never commit or ship it (the mod's .gitignore lists it); write it again with each game update.\n"
    + "// Each component type's paths (through the files it names: \"LifeParameters/MaxLife\") and their types.\n"
    + "import type { Value } from \"longshot\";\nimport type { ContentRelative } from \"longshot/content\";\n\n";
  for (const [type, paths] of Object.entries(scan.types)) {
    out += `export type ${ident(type)}Paths = {\n`;   // (a type, not an interface: it fits the index signature it augments)
    for (const [p, ts] of Object.entries(paths))
      out += p.includes("#")
        ? `  readonly [path: \`${p.replace(/[`\\$]/g, "").replaceAll("#", "${number}")}\`]: ${tsOf(ts)};\n`
        : `  readonly ${JSON.stringify(p)}?: ${tsOf(ts)};\n`;
    out += "};\n";
  }
  out += "\ndeclare module \"longshot/content\" {\n  interface ContentComponents {\n";
  for (const [ref, ts] of Object.entries(scan.refs)) {
    const known = ts.filter((t) => scan.types[t]);
    if (!known.length || !/^[A-Za-z0-9]+$/.test(ref))
      continue;
    const t = known.map((x) => `${ident(x)}Paths`).join(" | ");
    out += `    readonly ${ref}?: ${t};\n`;
    if (ref.endsWith("Ref") && ref.length > 3 && !scan.refs[ref.slice(0, -3)])
      out += `    readonly ${ref.slice(0, -3)}?: ${t};\n`;
  }
  return out + "  }\n}\n";
}

/** Writes longshot-components.d.ts and .json beside mod.json: { files, actors, types } */
export function writeComponentTypes(modDir, gameDir, options = {}) {
  const scan = scanComponents(romfsOf(path.resolve(gameDir)), options);
  const dir = path.resolve(modDir);
  const dts = path.join(dir, "longshot-components.d.ts"), json = path.join(dir, "longshot-components.json");
  fs.writeFileSync(dts, componentTypes(scan));
  fs.writeFileSync(json, JSON.stringify({ written: "longshot-mod types --game: the player's own game files; never commit or ship",
    refs: scan.refs, types: scan.types }) + "\n");
  return { files: [dts, json], actors: scan.actors, types: Object.keys(scan.types).length };
}

// ---- the fake game's check ----
/** The mod's longshot-components.json, or null. */
export function readComponentTypes(modDir) {
  try {
    const j = JSON.parse(fs.readFileSync(path.join(modDir, "longshot-components.json"), "utf8"));
    return j && typeof j === "object" && j.refs && j.types ? j : null;
  } catch {
    return null;
  }
}

const fits = (ts, v) => ts.some((t) => {
  if (t.endsWith("[]"))
    return Array.isArray(v);
  if (["int", "uint", "int64", "uint64"].includes(t))
    return Number.isInteger(v) || (v !== null && typeof v === "object");   // ($add / $mul: a relative change)
  if (["float", "double"].includes(t))
    return typeof v === "number" || (v !== null && typeof v === "object");
  return t === "bool" ? typeof v === "boolean" : t === "string" ? typeof v === "string" : t === "null" ? v === null : true;
});

/** What a declaration's components would not apply as, against the game's types: a list of problems. */
export function checkComponents(types, decl) {
  const problems = [];
  for (const list of ["params", "components"])
    for (const [k, paths] of Object.entries(decl.def[list] ?? {})) {
      const ts = types.refs[k] ?? types.refs[k + "Ref"];
      if (!ts) {
        problems.push(`${decl.name}: the game's actors have no component ${k}`);
        continue;
      }
      for (const [p, v] of Object.entries(paths ?? {})) {
        const clean = p.replace(/^\//, "").split("/").map((x) => (/^(0|[1-9][0-9]*)$/.test(x) ? "#" : x)).join("/");
        const shown = p.replace(/^\//, "");
        const want = ts.map((t) => types.types[t]?.[clean] ?? types.types[t]?.[shown]).filter(Boolean).flat();
        if (!want.length)
          problems.push(`${decl.name}: ${k} has no ${shown} in the game's ${ts.join(" or ")}`);
        else if (!fits(want, v))
          problems.push(`${decl.name}: ${k}'s ${shown} is ${want.join(" or ")} in the game, not ${JSON.stringify(v)}`);
      }
    }
  return problems;
}
