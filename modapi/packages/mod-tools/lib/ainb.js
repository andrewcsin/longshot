// longshot-mod types --game: the game's behaviour-tree schema (what each node class of the game's trees takes), read
// from the player's own copy of the game on their PC into longshot-ainb-schema.txt beside the mod's mod.json, which the
// fake game checks content.tree's new nodes ("add") against. host/mod_ainb_add.c makes the same file of the same game
// files in the game folder's modcache/ (its lines and rules: host/mod_ainb_add.h), and tests/test_mod_ainb.py holds the
// two to the same bytes. Made of the game's files: the player's, never committed (the examples' .gitignore lists it) and
// never packed (lib/pack.js leaves it out). docs/modding/behaviour.md#new-nodes.
//
// What it reads: each category's NodeDefinition file (AI/, Logic/, Sequence/NodeDefinition/*.aidefn.byml.zs, zstd with
// the dictionary zs.zsdic of Pack/ZsDic.pack.zs: a BYML of each class's inputs and tags), and every behaviour tree of the
// RomFS (AINB 0x408, loose and in every pack: Pack/**/*.pack.zs, zstd SARC archives with the dictionary pack.zsdic).

import fs from "node:fs";
import path from "node:path";
import { decompress, readByml, readSarc, romfsOf } from "./components.js";

const TYPES = ["int", "bool", "float", "string", "vec3", "ptr"];
const IMM = [12, 12, 12, 12, 20, 12], IN = [16, 16, 16, 16, 24, 20], OUT = [4, 4, 4, 4, 4, 8];
const BUILTINS = new Set([1, 2, 3, 6, 7]);
const utf8 = (s) => Buffer.from(s, "utf8");
/** strcmp of two strings' UTF-8 (the C builder's order) */
const cmp = (a, b) => Buffer.compare(utf8(a), utf8(b));
const hex = (w) => "0x" + (w >>> 0).toString(16).padStart(8, "0");
const fbits = (v) => {
  const b = Buffer.alloc(4);
  b.writeFloatLE(v);
  return b.readUInt32LE(0);
};

// ---- a tree, read for the schema (the format: host/mod_ainb_model.h)
/** The nodes of an AINB 0x408 file as the schema needs them, or null when it is not one. */
export function readTree(b) {
  try {
    if (b.length < 0x74 || b.toString("latin1", 0, 4) !== "AIB " || b.readUInt32LE(4) !== 0x408)
      return null;
    const u32 = (o) => b.readUInt32LE(o), u16 = (o) => b.readUInt16LE(o), i16 = (o) => b.readInt16LE(o);
    const pool = u32(0x24);
    const str = (o) => {
      const at = pool + o;
      if (at >= b.length)
        return null;
      const z = b.indexOf(0, at);
      return z < 0 ? null : b.toString("utf8", at, z);
    };
    const ncmd = u32(0x0C), nn = u32(0x10), nodesAt = 0x74 + 0x18 * ncmd;
    const imm = [], io = [];
    for (let t = 0; t < 6; t++)
      imm.push([u32(u32(0x2C) + 4 * t), t < 5 ? u32(u32(0x2C) + 4 * (t + 1)) : u32(0x34)]);
    for (let j = 0; j < 12; j++)
      io.push([u32(u32(0x34) + 4 * j), j < 11 ? u32(u32(0x34) + 4 * (j + 1)) : u32(0x38)]);
    const bodies = [];
    for (let i = 0; i < nn; i++)
      bodies.push(u32(nodesAt + 0x3C * i + 0x14));
    const after = Math.min(...[u32(0x40), u32(0x3C), u32(0x2C)].filter((x) => x));
    const sorted = [...bodies].sort((x, y) => x - y);
    const bodyEnd = (st) => sorted.find((x) => x > st) ?? after;
    const repl = u32(0x48), x6c = u32(0x6C);
    const tree = { cat: str(u32(0x60)) ?? "", repl: x6c - repl >= 4 && u16(repl + 2) > 0, nodes: [] };
    for (let i = 0; i < nn; i++) {
      const e = nodesAt + 0x3C * i, body = bodies[i];
      const node = { type: u16(e), flags: b[e + 6], attach: u16(e + 4) > 0, name: str(u32(e + 8)), sig: "", ok: true,
        params: [[], [], []], values: [[], []], children: [] };
      for (let w = 0; w < 18 && node.ok; w++) {
        const t = w < 6 ? w : (w - 6) >> 1, out = w >= 6 && ((w - 6) & 1) === 1, kind = w < 6 ? 0 : out ? 2 : 1;
        const [a0, a1] = w < 6 ? imm[w] : io[w - 6];
        const sz = w < 6 ? IMM[t] : out ? OUT[t] : IN[t];
        const pairAt = w < 6 ? body + 8 * w : body + 0x30 + 8 * (w - 6);
        const first = u32(pairAt), count = u32(pairAt + 4);
        if (count > 4096 || (first + count) * sz > a1 - a0) {
          node.ok = false;
          break;
        }
        for (let k = 0; k < count; k++) {
          const en = a0 + (first + k) * sz;
          const pn = str(out ? u32(en) & 0x7FFFFFFF : u32(en)) ?? "?";
          const pc = t === 5 && (w < 6 || out) ? str(u32(en + 4)) : null;
          node.sig += `${w < 6 ? "p" : out ? "o" : "i"}${t} ${pn} ${pc ?? "-"}\n`;
          node.params[kind].push({ t, name: pn, cls: pc });
          if (kind === 0)
            node.values[0].push(t !== 5 && !(u32(en + 4) & 0x80000000) ? token(t, b, en + 8, str) : null);
          else if (kind === 1) {
            const src = t === 5 ? en + 8 : en + 4, fl = u32(src + 4);
            node.values[1].push(t !== 5 && i16(src) === -1 && !(fl & 0x80000000)
              ? { tok: token(t, b, en + 12, str), atDefault: (fl & 0x01000000) !== 0 } : null);
          }
        }
      }
      const cnt = b[body + 0x90 + 4], firstLink = b[body + 0x91 + 4];
      let tot = 0;
      for (let t = 0; t < 10; t++)
        tot += b[body + 0x90 + 2 * t];
      for (let k = 0; k < cnt; k++) {
        const at = firstLink + k;
        if (at >= tot)
          break;
        const o = u32(body + 0xA4 + 4 * at), next = at + 1 < tot ? u32(body + 0xA4 + 4 * (at + 1)) : bodyEnd(body);
        node.children.push({ size: next - o, name: str(u32(o + 4)) });
      }
      tree.nodes.push(node);
    }
    return tree;
  } catch {
    return null;
  }
}

function token(t, b, at, str) {
  switch (t) {
  case 0: return String(b.readInt32LE(at));
  case 1: return b.readUInt32LE(at) ? "true" : "false";
  case 2: return hex(b.readUInt32LE(at));
  case 3: return JSON.stringify(str(b.readUInt32LE(at)) ?? "");
  case 4: return [0, 4, 8].map((k) => hex(b.readUInt32LE(at + k))).join(",");
  default: return "-";
  }
}

// ---- the schema made (host/mod_ainb_add.c's rules, the same lines)
const ZERO = ["0", "false", "0x00000000", "\"\"", "0x00000000,0x00000000,0x00000000", "-"];
const DEF_TYPES = { Int: 0, Bool: 1, Float: 2, String: 3, Vector3: 4 };
const NUMERIC = /^[-+]?([0-9]+\.?[0-9]*|\.[0-9]+)([eE][-+]?[0-9]+)?$/, WHOLE = /^[-+]?[0-9]+$/;

function mode(hist) {
  let best = null;
  for (const [tok, n] of hist)
    if (!best || n > best[1] || (n === best[1] && cmp(tok, best[0]) < 0))
      best = [tok, n];
  return best ? best[0] : null;
}
const numOf = (v) => (v && ["float", "double", "int", "uint"].includes(v.t) ? v.v
  : v && v.t === "string" && NUMERIC.test(v.v) ? Number(v.v) : null);
function defToken(v, t) {
  if (!v)
    return null;
  switch (t) {
  case 1: return v.t === "bool" ? (v.v ? "true" : "false") : null;
  case 0:
    if (v.t === "int")
      return String(v.v | 0);
    if (v.t === "string" && WHOLE.test(v.v)) {
      const x = Number.parseInt(v.v, 10);
      return x >= -2147483648 && x <= 2147483647 ? String(x) : null;
    }
    return null;
  case 2: { const n = numOf(v); return n === null ? null : hex(fbits(n)); }
  case 3: return v.t === "string" ? JSON.stringify(v.v) : null;
  case 4: {
    if (!Array.isArray(v) || v.length !== 3)
      return null;
    const ns = v.map(numOf);
    return ns.some((n) => n === null) ? null : ns.map((n) => hex(fbits(n))).join(",");
  }
  }
  return null;
}

/** A schema builder: definitions(category, bytes of its NodeDefinition BYML), tree(member | null, bytes), end(key). */
export class TreeSchemaBuilder {
  constructor() {
    this.cls = new Map();     // "cat\0name" -> class
    this.trees = new Map();   // member -> {cat, repl}
    this.defs = new Map();    // category -> its NodeDefinition (plain values)
    this.read = 0;
    this.unread = 0;
  }

  definitions(category, bytes) {
    try {
      const d = readByml(bytes);
      if (!d || typeof d !== "object" || Array.isArray(d) || "t" in d)
        return false;
      if (!this.defs.has(category))
        this.defs.set(category, d);
      return true;
    } catch {
      return false;
    }
  }

  tree(member, bytes) {
    const t = readTree(bytes);
    if (!t) {
      this.unread++;
      return;
    }
    this.read++;
    if (member) {
      const had = this.trees.get(member);
      if (had)
        had.repl ||= t.repl;
      else
        this.trees.set(member, { cat: t.cat, repl: t.repl });
    }
    for (const n of t.nodes) {
      const name = n.type === 0 ? n.name : BUILTINS.has(n.type) ? `#${n.type}` : null;
      if (!name)
        continue;
      const key = `${t.cat}\0${name}`;
      let c = this.cls.get(key);
      if (!c)
        this.cls.set(key, c = { cat: t.cat, name, type: n.type, uses: 0, flags: new Array(256).fill(0), multi: false,
          attach: false, oddChild: false, sig: null, params: null, hp: null, hin: null, hall: null, slots: new Set() });
      c.uses++;
      c.flags[n.flags]++;
      if (n.attach)
        c.attach = true;
      if (!n.ok)
        continue;
      if (c.sig === null) {
        c.sig = n.sig;
        c.params = n.params;
        c.hp = n.params[0].map(() => new Map());
        c.hin = n.params[1].map(() => new Map());
        c.hall = n.params[1].map(() => new Map());
      } else if (c.sig !== n.sig) {
        c.multi = true;
        continue;
      }
      n.values[0].forEach((tok, k) => {
        if (tok !== null)
          c.hp[k].set(tok, (c.hp[k].get(tok) ?? 0) + 1);
      });
      n.values[1].forEach((v, k) => {
        if (!v)
          return;
        if (v.atDefault)
          c.hin[k].set(v.tok, (c.hin[k].get(v.tok) ?? 0) + 1);
        c.hall[k].set(v.tok, (c.hall[k].get(v.tok) ?? 0) + 1);
      });
      if (n.type === 0)
        for (const ch of n.children) {
          if (ch.size !== 8)
            c.oddChild = true;
          if (ch.name !== null)
            c.slots.add(ch.name);
        }
    }
  }

  _def(c) {
    const d = this.defs.get(c.cat);
    return d && Object.prototype.hasOwnProperty.call(d, c.name) ? d[c.name] : null;
  }

  static _defInput(def, name) {
    const ins = def?.Inputs;
    if (!ins || typeof ins !== "object" || Array.isArray(ins) || "t" in ins)
      return null;
    for (const [ty, of] of Object.entries(ins).sort(([a], [b]) => cmp(a, b)))
      if (of && typeof of === "object" && !Array.isArray(of) && !("t" in of) && Object.prototype.hasOwnProperty.call(of, name))
        return { ty, entry: of[name] };
    return null;
  }

  _deny(c) {
    const def = c.type === 0 ? this._def(c) : null;
    let tags = "", oneShot = false, execute = false, generic = false, badTag = null;
    const tg = def?.Tags;
    (Array.isArray(tg) ? tg : []).forEach((t, i) => {
      if (!t || t.t !== "string")
        return;
      tags += (i ? "," : "") + t.v;
      if (t.v === "OneShot")
        oneShot = true;
      else if (t.v === "Execute")
        execute = true;
      else if (t.v === "Generic" || t.v === "Blackboard")
        generic = true;
      if (!badTag && (t.v.startsWith("Event") || t.v === "Flowchart" || t.v === "Debug" || t.v === "Query"))
        badTag = t.v;
    });
    tags ||= "-";
    const no = (why) => ({ tags, why });
    if (c.multi)
      return no("its parameters differ between the game's trees");
    if (c.sig === null)
      return no("no use of it could be read");
    if (c.type !== 0)
      return { tags, why: null };
    if (!def)
      return no("its category's NodeDefinition has no such class");
    if (badTag)
      return no(`tagged ${badTag}${badTag === "Query" ? " (a condition: it needs data links)" : ""}`);
    if (!oneShot && !(execute && generic))
      return no("not tagged OneShot, nor Execute with Generic or Blackboard");
    let m = 0;
    for (let f = 0; f < 256; f++)
      if (c.flags[f] > c.flags[m])
        m = f;
    if (m)
      return no(`its nodes' flags are 0x${m.toString(16)}`);
    if (c.attach)
      return no("its nodes have attachments");
    if (c.oddChild)
      return no("its children are of a kind this does not write");
    if (c.params[0].some((p) => p.t === 5))
      return no("a parameter of it is a pointer");
    for (const p of c.params[1]) {
      if (p.t === 5)
        return no("an input of it is a pointer (it needs a node or the blackboard to give it)");
      const di = TreeSchemaBuilder._defInput(def, p.name);
      if (!di)
        return no("its NodeDefinition and its trees' inputs differ");
      const ft = DEF_TYPES[di.ty];
      if (ft !== undefined && ft !== p.t)
        return no("its NodeDefinition and its trees' inputs differ");
    }
    return { tags, why: null };
  }

  /** The schema's text. */
  end(key) {
    let out = `longshot ainb schema 1\nkey ${key ?? "-"}\n`;
    const all = [...this.cls.values()].sort((a, b) => cmp(a.cat, b.cat) || cmp(a.name, b.name));
    for (const c of all) {
      const { tags, why } = this._deny(c);
      if (why) {
        out += `deny ${c.cat} ${c.name} ${c.uses} ${tags} ${why}\n`;
        continue;
      }
      out += `class ${c.cat} ${c.name} ${c.uses} 0 ${tags}\n`;
      const def = c.type === 0 ? this._def(c) : null;
      c.params[0].forEach((p, k) => {
        out += `param ${TYPES[p.t]} ${p.name} ${mode(c.hp[k]) ?? ZERO[p.t]}\n`;
      });
      c.params[1].forEach((p, k) => {
        const di = def ? TreeSchemaBuilder._defInput(def, p.name) : null;
        let v = null;
        if (di && DEF_TYPES[di.ty] === p.t && di.entry && typeof di.entry === "object" && !Array.isArray(di.entry) && !("t" in di.entry))
          v = defToken(di.entry.default, p.t);
        v ??= mode(c.hin[k]) ?? mode(c.hall[k]);
        out += `input ${TYPES[p.t]} ${p.name} ${v ?? "-"}\n`;
      });
      for (const p of c.params[2])
        out += `output ${TYPES[p.t]} ${p.name} ${p.cls ?? "-"}\n`;
      for (const s of [...c.slots].sort(cmp))
        out += `slot ${s}\n`;
    }
    for (const [m, t] of [...this.trees].sort(([a], [b]) => cmp(a, b)))
      out += `tree ${m} ${t.cat} ${t.repl ? 1 : 0}\n`;
    return out;
  }
}

/** The schema of a game RomFS: { text, trees, unread, packs }. */
export function scanTreeSchema(romfs) {
  const dictPack = path.join(romfs, "Pack", "ZsDic.pack.zs");
  const dicts = fs.existsSync(dictPack) ? readSarc(decompress([dictPack], null)[0]) : new Map();
  const b = new TreeSchemaBuilder();
  const walk = (rel, depth, out) => {
    let names;
    try {
      names = fs.readdirSync(path.join(romfs, rel), { withFileTypes: true });
    } catch {
      return;
    }
    for (const e of names) {
      if (e.name.startsWith("."))
        continue;
      const sub = `${rel}/${e.name}`;
      if (e.isDirectory()) {
        if (depth < 3)
          walk(sub, depth + 1, out);
      } else if (e.name.endsWith(".pack.zs") || e.name.endsWith(".ainb") || e.name.endsWith(".aidefn.byml.zs"))
        out.push(sub);
    }
  };
  const files = [];
  for (const top of ["Pack", "AI", "Logic", "Sequence"])
    walk(top, 0, files);
  files.sort(cmp);
  for (const cat of ["AI", "Logic", "Sequence"]) {   // (each category's NodeDefinition: its last by name)
    const def = files.filter((f) => f.startsWith(`${cat}/NodeDefinition/`) && f.endsWith(".aidefn.byml.zs")).at(-1);
    if (def)
      b.definitions(cat, decompress([path.join(romfs, def)], dicts.get("zs.zsdic") ?? null)[0]);
  }
  for (const f of files.filter((x) => x.endsWith(".ainb")))
    b.tree(null, fs.readFileSync(path.join(romfs, f)));
  const packs = files.filter((x) => x.endsWith(".pack.zs") && x !== "Pack/ZsDic.pack.zs");
  let read = 0;
  for (let i = 0; i < packs.length; i += 512) {
    const part = packs.slice(i, i + 512);
    let bufs;
    try {
      bufs = decompress(part.map((p) => path.join(romfs, p)), dicts.get("pack.zsdic") ?? null);
    } catch {
      bufs = part.map((p) => {
        try {
          return decompress([path.join(romfs, p)], dicts.get("pack.zsdic") ?? null)[0];
        } catch {
          return null;
        }
      });
    }
    for (const buf of bufs) {
      let members;
      try {
        members = buf ? readSarc(buf) : null;
      } catch {
        members = null;
      }
      if (!members)
        continue;
      read++;
      for (const [m, bytes] of members)
        if (m.endsWith(".ainb"))
          b.tree(m, bytes);
    }
  }
  return { text: b.end("-"), trees: b.read, unread: b.unread, packs: read };
}

export const SCHEMA_FILE = "longshot-ainb-schema.txt";
/** Writes longshot-ainb-schema.txt beside mod.json: { file, trees, classes } */
export function writeTreeSchema(modDir, gameDir) {
  const s = scanTreeSchema(romfsOf(path.resolve(gameDir)));
  const file = path.join(path.resolve(modDir), SCHEMA_FILE);
  fs.writeFileSync(file, s.text);
  return { file, trees: s.trees, classes: s.text.split("\n").filter((l) => l.startsWith("class ")).length };
}

// ---- the fake game's check of a tree's new nodes (host/mod_ainb_add.c's add_one, the same words)
/** The mod's longshot-ainb-schema.txt, or null. */
export function readTreeSchema(modDir) {
  try {
    const t = fs.readFileSync(path.join(modDir, SCHEMA_FILE), "utf8");
    return t.startsWith("longshot ainb schema 1\n") ? parseSchema(t) : null;
  } catch {
    return null;
  }
}

/** A schema's text as { classes: Map("cat\0name" -> class), trees: Map(member -> {cat, repl}) }. */
export function parseSchema(text) {
  const classes = new Map(), trees = new Map();
  let c = null;
  for (const line of text.split("\n")) {
    const w = line.split(" ");
    if (w[0] === "class" || w[0] === "deny") {
      c = { cat: w[1], name: w[2], denied: w[0] === "deny", why: w[0] === "deny" ? w.slice(5).join(" ") : null,
        params: [], inputs: [], outputs: [], slots: [] };
      classes.set(`${w[1]}\0${w[2]}`, c);
    } else if (w[0] === "tree") {
      c = null;
      trees.set(w[1], { cat: w[2], repl: w[3] === "1" });
    } else if (c && (w[0] === "param" || w[0] === "input")) {
      const rest = line.slice(w[0].length + w[1].length + w[2].length + 3);
      (w[0] === "param" ? c.params : c.inputs).push({ t: w[1], name: w[2], val: rest === "-" ? null : rest });
    } else if (c && w[0] === "output") {
      c.outputs.push({ t: w[1], name: w[2] });
    } else if (c && w[0] === "slot") {
      c.slots.push(w[1]);
    }
  }
  return { classes, trees };
}

const KINDS = { sequence: 2, simultaneous: 3, "selector.bool": 7, "selector.int": 1, "selector.random": 6 };
function valueProblem(t, v, what) {
  switch (t) {
  case "int": return Number.isInteger(v) && v >= -2147483648 && v <= 2147483647 ? null : `${what} is an int: a whole number of 32 bits`;
  case "bool": return typeof v === "boolean" ? null : `${what} is a bool: true or false`;
  case "float": return typeof v === "number" && v <= 3.4e38 && v >= -3.4e38 ? null : `${what} is a float: a number`;
  case "string": return typeof v === "string" && Buffer.byteLength(v) <= 1023 ? null : `${what} is a string (at most 1023 bytes)`;
  case "vec3":
    if (!Array.isArray(v) || v.length !== 3)
      return `${what} is a vec3: [x, y, z]`;
    return v.every((x) => typeof x === "number") ? null : `${what} is a vec3: [x, y, z] of numbers`;
  }
  return `${what} is a pointer: a new node cannot have one yet`;
}
function near(schema, cat, name) {
  const best = [];
  for (const c of schema.classes.values()) {
    if (c.denied || c.cat !== cat || c.name.startsWith("#"))
      continue;
    let k = 0;
    while (k < c.name.length && c.name[k] === name[k])
      k++;
    const at = best.findIndex((b) => k > b[1]);
    if (at >= 0 || best.length < 3) {
      best.splice(at >= 0 ? at : best.length, 0, [c.name, k]);
      best.length = Math.min(best.length, 3);
    }
  }
  return best.map((b) => b[0]).join(", ");
}

/** What a tree declaration's new nodes would be refused for in the game, against the player's own game's schema: a list. */
export function checkTreeAdds(schema, decl) {
  const add = decl.def.add ?? [];
  if (!add.length)
    return [];
  const where = `tree ${decl.id} (${decl.name})`;
  const tree = schema.trees.get(decl.def.from);
  if (!tree)
    return [`${where}: the game's packs have no tree ${decl.def.from}`];
  if (tree.repl)
    return [`${where}: the tree has a child-replacement table: nodes cannot be added to it yet`];
  const problems = [];
  add.forEach((d, k) => {
    const what = `add[${k}] (${d.id})`;
    const name = d.kind !== undefined ? `#${KINDS[d.kind]}` : d.class;
    const shown = d.kind ?? d.class;
    const c = schema.classes.get(`${tree.cat}\0${name}`);
    if (!c) {
      const n = near(schema, tree.cat, name);
      problems.push(`${where}: ${what}: ${name} is no class the game's ${tree.cat} trees use (the game may not have it there)`
        + (n ? `; near it: ${n}` : ""));
      return;
    }
    if (c.denied) {
      problems.push(`${where}: ${what}: ${shown} may not be a new node: ${c.why}`);
      return;
    }
    const list = (ps) => (ps.length ? ps.map((p) => `${p.t} ${p.name}`).join(", ") : "none");
    for (const [field, mine, other, word] of [["params", c.params, c.inputs, "parameter"], ["inputs", c.inputs, c.params, "input"]])
      for (const [key, v] of Object.entries(d[field] ?? {})) {
        const p = mine.find((x) => x.name === key);
        if (!p) {
          const elsewhere = other.some((x) => x.name === key)
            ? (field === "inputs" ? ": it is a parameter, in \"params\"" : ": it is an input, in \"inputs\"") : "";
          problems.push(`${where}: ${what}: ${shown} has no ${word} "${key}"${elsewhere} (its ${field === "params" ? "parameters" : "inputs"}: ${list(mine)})`);
          continue;
        }
        const bad = valueProblem(p.t, v, `${what}: ${shown}'s ${word} ${p.name}`);
        if (bad)
          problems.push(`${where}: ${bad}`);
      }
    for (const p of c.inputs)
      if (p.t !== "ptr" && p.val === null && !Object.prototype.hasOwnProperty.call(d.inputs ?? {}, p.name))
        problems.push(`${where}: ${what}: ${shown}'s input ${p.name} has no default: give it a value`);
    if (d.class !== undefined && d.children !== undefined)
      for (const slot of Object.keys(d.children))
        if (!c.slots.includes(slot))
          problems.push(`${where}: ${what}: children.${slot}: ${d.class} has no child slot ${slot}`);
    if (d.kind === "selector.int") {
      const seen = new Set();
      (d.cases ?? []).forEach((cs, q) => {
        if (seen.has(cs.is))
          problems.push(`${where}: ${what}: cases[${q}]: case ${cs.is} is there twice`);
        seen.add(cs.is);
      });
    }
  });
  // (a new node no node or command leads to: the game refuses it; here, one no other new node and no change names)
  const named = new Set();
  const refs = (v) => {
    if (typeof v === "string")
      named.add(v);
  };
  for (const d of add) {
    if (Array.isArray(d.children))
      d.children.forEach(refs);
    else if (d.children && typeof d.children === "object")
      Object.values(d.children).forEach(refs);
    (d.cases ?? []).forEach((cs) => refs(cs.child));
    refs(d.default);
  }
  for (const o of decl.def.patch ?? [])
    if (o.op === "link" || o.op === "root")
      refs(o.to);
  add.forEach((d, k) => {
    if (!named.has(d.id))
      problems.push(`${where}: add[${k}]: no command reaches it (link it from a node of the tree, or make it a command's root)`);
  });
  return problems;
}
