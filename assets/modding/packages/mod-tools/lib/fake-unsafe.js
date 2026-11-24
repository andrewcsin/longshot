// The fake game's unsafe tier (docs/modding/unsafe.md): guest memory by address (longshot/memory), the game's files
// (longshot/romfs) and the mod's own hook sites (longshot/hooks), as host/modapi/memory.c and hooks.c serve them, by the
// same rules and with the same messages where a test reads them.
//
// Nothing here comes from the game: the memory a test maps holds what the test puts there, a RomFS file what the test adds.
//
//   game.memory.map(address, size | bytes, { kind })   a part of the fake memory ("code", "readOnly", "data", "heap",
//                                                      "region"; "system" is Longshot's own, refused), zeroed or the bytes
//   game.memory.poke(address, bytes), peek(address, n) what the game writes, and what is there now (after the frame's writes)
//   game.romfs.add(path, bytes | text), remove(path)   a file the game is served
//   game.sites                                         the mod's sites.toml, read as the build reads it; every site built
//                                                      unless notBuilt(name, why) says otherwise (before the first frame);
//                                                      a row naming one of the game's sites takes its definition from the
//                                                      checkout's host/game/sites.toml, or define(engine, def)
//   game.sites.reach(name, args, { answer })           the game reaches the site with these arguments: a serial site's
//                                                      listeners run now, in order ({ answer, args } back: what the
//                                                      filters changed, the last answer given); a worker site's are told
//                                                      at the next frame, after the actors' events
//   game.sites.value(name)                             what hooks.setValue set for a data rule site (0: off)

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { ApiError } from "./services.js";

export const READ_MAX = 65536;
export const WRITES_A_FRAME = 64;
export const WRITE_BYTES_A_FRAME = 256 << 10;
export const ROMFS_MAX = 4 << 20;
export const RING = 256;
const KINDS = ["code", "readOnly", "data", "heap", "region", "system"];
const hex = (n) => "0x" + n.toString(16);

/** The game's memory as a test maps it: parts, each one Uint8Array (shared by every mod of the game). */
export class FakeMemory {
  constructor() {
    this._parts = [];   // {start, size, kind, bytes}, in address order
    /** Every write made: {frame, mod, address, length} */
    this.writes = [];
  }

  /** A part of the game's memory: zeroed (size) or holding bytes, of a kind (default "data"). */
  map(address, sizeOrBytes, { kind = "data" } = {}) {
    if (!KINDS.includes(kind))
      throw new Error(`memory.map: kind is one of ${KINDS.join(", ")}`);
    const bytes = typeof sizeOrBytes === "number" ? new Uint8Array(sizeOrBytes) : Uint8Array.from(sizeOrBytes);
    if (!Number.isSafeInteger(address) || address < 0 || !bytes.length)
      throw new Error("memory.map: an address of 0 or more and at least one byte");
    if (this._parts.some((p) => address < p.start + p.size && p.start < address + bytes.length))
      throw new Error(`memory.map: ${hex(address)} overlaps a part already mapped`);
    this._parts.push({ start: address, size: bytes.length, kind, bytes });
    this._parts.sort((a, b) => a.start - b.start);
    return this;
  }

  /** The part at address goes (the game unmapped it): a write queued into it is dropped. */
  unmap(address) {
    this._parts = this._parts.filter((p) => !(address >= p.start && address < p.start + p.size));
    return this;
  }

  poke(address, bytes) {
    const p = this._part(address, bytes.length);
    if (!p)
      throw new Error(`memory.poke: ${hex(address)} is not in one mapped part`);
    p.bytes.set(bytes, address - p.start);
    return this;
  }

  peek(address, n) {
    const p = this._part(address, n);
    if (!p)
      throw new Error(`memory.peek: ${hex(address)} is not in one mapped part`);
    return p.bytes.slice(address - p.start, address - p.start + n);
  }

  _part(address, n) {
    return this._parts.find((p) => n > 0 && address >= p.start && address + n <= p.start + p.size) ?? null;
  }

  // host/modapi/memory.c check: the part, or the error it is refused with
  _check(what, address, length, write) {
    if (!Number.isSafeInteger(address) || address < 0)
      throw new ApiError("ArgumentError", `${what}: address ${address} is not a guest address (0 or more)`);
    if (length < 1 || length > READ_MAX)
      throw new ApiError("ArgumentError", `${what}: ${write ? "writes" : "reads"} ${length} bytes: 1 to ${READ_MAX} at once`);
    const refuse = (reason, msg) => {
      throw new ApiError("MemoryError", `${what}: ${hex(address)}..${hex(address + length)} ${msg}`,
        { address: hex(address), reason });
    };
    const p = this._part(address, length);
    if (!p)
      refuse("unmapped", "is not memory the game was given in one piece (memory.regions() lists it)");
    if (p.kind === "system")
      refuse("system", "is Longshot's own memory, not the game's");
    if (write && p.kind === "code")
      refuse("code", "is the game's code: it is compiled ahead of time, so writing it changes nothing that runs (an ExeFS "
        + "patch or a site of the mod's sites.toml is the way)");
    if (write && p.kind === "readOnly")
      refuse("readOnly", "is the game's read-only data");
    return p;
  }

  _regions() {
    return this._parts.filter((p) => p.kind !== "system").slice(0, 4096)
      .map((p) => ({ start: p.start, size: p.size, kind: p.kind, writable: p.kind !== "code" && p.kind !== "readOnly" }));
  }
}

/** The game's files as the game is served them. */
export class FakeRomfs {
  constructor() {
    this._files = new Map();
  }

  add(file, data) {
    this._files.set(file, typeof data === "string" ? new TextEncoder().encode(data) : Uint8Array.from(data));
    return this;
  }

  remove(file) {
    this._files.delete(file);
    return this;
  }
}

// host/modapi/memory.c romfs_path_ok
function romfsPath(what, p) {
  const bad = !p.length || p.length > 512 || p.startsWith("/") || p.endsWith("/")
    || p.split("/").some((part) => !part || part === "." || part === ".." || /[\x00-\x1f\x7f\\:]/.test(part));
  if (bad)
    throw new ApiError("ArgumentError", `${what}: "${p.slice(0, 200)}" is not a RomFS path (folders joined by '/', no `
      + "leading '/', no '.' or '..')");
}

// ---- the services (lib/services.js names them) ----

export function memoryRead(game, address, length) {
  const p = game.memory._check("longshot/memory read()", address, length, false);
  return p.bytes.slice(address - p.start, address - p.start + length);
}

export function memoryWrite(game, address, data) {
  game.memory._check("longshot/memory write()", address, data.length, true);
  const mine = game._memoryQueue;
  const bytes = mine.reduce((n, w) => n + w.data.length, 0);
  if (mine.length >= WRITES_A_FRAME || bytes + data.length > WRITE_BYTES_A_FRAME)
    throw new ApiError("LimitError", `longshot/memory write(): a mod writes at most ${WRITES_A_FRAME} times and `
      + `${WRITE_BYTES_A_FRAME >> 10} KB a frame (this frame's are made after update)`);
  mine.push({ address, data: Uint8Array.from(data) });
}

/** After update and the flags' writes: the frame's memory writes, each checked again (an unmapped one is dropped). */
export function applyMemory(game) {
  const queue = game._memoryQueue.splice(0);
  for (const w of queue) {
    const p = game.memory._part(w.address, w.data.length);
    if (!p || !["data", "heap", "region"].includes(p.kind)) {
      game._pushLog("warn", `its write of ${w.data.length} bytes at ${hex(w.address)} is dropped: the range is `
        + `${p ? p.kind : "unmapped"} now`);
      continue;
    }
    p.bytes.set(w.data, w.address - p.start);
    game.memory.writes.push({ frame: game.frame, mod: game.manifest.id, address: w.address, length: w.data.length });
  }
}

export function romfsRead(game, file, options = {}) {
  const what = "longshot/romfs read()";
  romfsPath(what, file);
  const offset = options.offset ?? 0;
  const want = options.length ?? ROMFS_MAX;
  if (offset < 0 || want < 0)
    throw new ApiError("ArgumentError", `${what}: offset and length are 0 or more`);
  if (want > ROMFS_MAX)
    throw new ApiError("LimitError", `${what}: at most ${ROMFS_MAX} bytes a read (4 MiB): read a larger file in parts, `
      + "with offset");
  const data = game.romfs._files.get(file);
  if (!data)
    throw new ApiError("UnknownNameError", `${what}: the game is served no file "${file}"`, { list: "romfs", value: file });
  if (options.length === undefined && data.length - Math.min(offset, data.length) > ROMFS_MAX)
    throw new ApiError("LimitError", `${what}: "${file}" is ${data.length} bytes, more than the ${ROMFS_MAX} a read `
      + "takes: read it in parts (offset, length)");
  return data.slice(Math.min(offset, data.length), Math.min(offset + want, data.length));
}

export function romfsSize(game, file) {
  romfsPath("longshot/romfs size()", file);
  const data = game.romfs._files.get(file);
  return data ? data.length : null;
}

// ---- the mod's own sites ----

const ARG = /^([xwsd])(\d+):([a-z0-9]+):([a-z][A-Za-z0-9]*)$/;
const TYPES = { x: ["ptr", "u64", "i64"], w: ["u32", "i32", "u16", "i16", "u8", "i8", "bool"], s: ["f32"], d: ["f64"] };
const FORMS = ["entry", "return", "after", "before", "branch", "allow"];
const NAME = /^[a-z][A-Za-z0-9]*(\.[a-z][A-Za-z0-9]*)*$/;
export const LISTENERS = 8;   // (host/modapi/hooks.c HOOKS_LISTENERS: listeners of one site)

/**
 * The game's own site definitions (host/game/sites.toml of the Longshot checkout this package is in, or LONGSHOT_DIR's):
 * {name: {thread, shape, at, canReturn, rule, args}}, {} when there is no checkout. Names and arguments only: nothing of
 * the game.
 */
export function engineSites(checkout) {
  const here = path.dirname(fileURLToPath(import.meta.url));
  for (const c of [checkout, process.env.LONGSHOT_DIR, path.resolve(here, "..", "..", "..", "..", "..")]) {
    const file = c && path.join(c, "host", "game", "sites.toml");
    if (file && fs.existsSync(file)) {
      const out = {};
      for (const r of parseToml(fs.readFileSync(file, "utf8")).site ?? [])
        out[r.name] = { thread: r.thread, shape: r.shape, at: r.at ?? "entry", canReturn: r.can_return === true,
          rule: r.rule ?? null, args: r.args ?? [] };
      return out;
    }
  }
  return {};
}

/** The mod's sites.toml (nx2/mod_sites.py's rules, the ones a listener meets), and which the fake build took. */
export class FakeSites {
  constructor(game) {
    this._game = game;
    this._sites = new Map();      // name -> {name, thread, shape, at, canReturn, rule, args: [{reg, type, name}], engine}
    this._notBuilt = new Map();   // name -> why
    this._listeners = new Map();  // name -> [callback id], in the order they listened
    this._values = new Map();
    this._queue = [];
    this._engine = null;
    /** Worker visits past the ring's room: counted and dropped, as in the game */
    this.dropped = 0;
    const file = path.join(game.modDir, "sites.toml");
    if (fs.existsSync(file))
      for (const s of readSites(fs.readFileSync(file, "utf8")))
        this._sites.set(s.name, s);
    for (const s of this._sites.values())
      if (s.engine)
        this._fill(s);
  }

  // A row naming one of the game's sites: its thread, form and arguments from the definitions (engineSites, or define())
  _fill(s, def) {
    this._engine ??= engineSites();
    const d = def ?? this._engine[s.engine];
    this._notBuilt.delete(s.name);
    if (!d) {
      this._notBuilt.set(s.name, `the game's site ${s.engine} is not in this game build's table (in the fake game: no `
        + "Longshot checkout to read host/game/sites.toml from, or game.sites.define())");
      return;
    }
    if (d.rule)
      return void this._notBuilt.set(s.name, `the game's site ${s.engine} is a data rule (its C reads a value): it has no `
        + "callback to chain");
    Object.assign(s, { thread: d.thread, at: d.at ?? "entry", canReturn: !!d.canReturn, rule: null,
      shape: d.thread === "serial" && d.shape === "filter" && d.at !== "replace" ? "filter" : "event",
      args: (d.args ?? []).map((a) => {
        const m = ARG.exec(a);
        if (!m)
          throw new Error(`sites.define: argument ${JSON.stringify(a)}: <register>:<type>:<name>`);
        return { reg: m[1], type: m[3], name: m[4] };
      }) });
    s.answers = s.canReturn || s.at === "branch" || s.at === "allow";
  }

  /**
   * One of the game's sites a row of the mod's sites.toml names (`site = "..."`), as its definition gives it (host/game/
   * sites.toml: { thread, shape, at, canReturn, args: ["x1:ptr:name", ...] }), where the fake game has no checkout to read
   * it from: before the first frame.
   */
  define(engine, def) {
    if (this._game.started)
      throw new Error("sites.define: before the first frame, as the game is built before it starts");
    const rows = [...this._sites.values()].filter((s) => s.engine === engine);
    if (!rows.length)
      throw new Error(`sites.define: no row of the mod's sites.toml names the game's site "${engine}"`);
    for (const s of rows)
      this._fill(s, def);
    return this;
  }

  /** The fake build did not take this site (as when it is not found in the player's build): before the first frame. */
  notBuilt(name, why = "not found in this game's code") {
    if (!this._sites.has(name))
      throw new Error(`sites.notBuilt: the mod's sites.toml has no site "${name}"`);
    if (this._game.started)
      throw new Error("sites.notBuilt: before the first frame, as the game is built before it starts");
    this._notBuilt.set(name, why);
    return this;
  }

  value(name) {
    return this._values.get(name) ?? 0;
  }

  // A mod is built whole or not at all (nx2/mod_sites.py): one site not built leaves every site out
  _built(name) {
    return this._sites.has(name) && this._notBuilt.size === 0;
  }

  _why() {
    const [name, why] = [...this._notBuilt][0] ?? [];
    return name ? `${name}: ${why}` : "";
  }

  _row(what, name) {
    const s = this._sites.get(name);
    if (!s)
      throw new ApiError("UnknownNameError", `${what}: no site "${name.slice(0, 64)}" in this game's build of the mod's `
        + "sites.toml", { list: "sites", value: name });
    if (!this._built(name))
      throw new ApiError("UnknownNameError", `${what}: the game was not built with site "${name}": ${this._why()}`,
        { list: "sites", value: name });
    return s;
  }

  _live(name) {
    const all = (this._listeners.get(name) ?? []).filter((cb) => this._game._callbackLive(cb));
    this._listeners.set(name, all);
    return all;
  }

  _listen(name, cb) {
    const what = "longshot/hooks listen()";
    const s = this._row(what, name);
    if (s.shape === "data")
      throw new ApiError("ArgumentError", `${what}: site "${name}" is a data rule: it has no listener (setValue sets what `
        + "it applies)");
    const all = this._live(name);
    if (all.length >= LISTENERS)
      throw new ApiError("LimitError", `${what}: site "${name}" has ${LISTENERS} listeners already, as many as a site takes `
        + "(off() one first)");
    all.push(cb);
  }

  _setValue(name, value) {
    const what = "longshot/hooks setValue()";
    const s = this._row(what, name);
    if (s.shape !== "data")
      throw new ApiError("ArgumentError", `${what}: site "${name}" is not a data rule (its sites.toml gives it no rule): `
        + "listen() to it instead");
    if (!(Math.abs(value) < 3.4e38))
      throw new ApiError("ArgumentError", `${what}: the factor is a finite number a float holds, not ${value}`);
    this._values.set(name, Math.fround(value));
  }

  // (one mod: each site alone at its point, 1 of 1, as the build gives a mod whose point no other mod's site shares)
  _list() {
    return [...this._sites.values()].map((s) => {
      const built = this._built(s.name);
      return { name: s.name, thread: s.thread, shape: s.shape, built, why: built ? "" : this._why(), engine: s.engine ?? "",
        place: built ? 1 : 0, chain: built ? 1 : 0 };
    });
  }

  /**
   * The game reaches one of the mod's sites with these arguments (by name; 64-bit integers as BigInt, which the listener
   * gets as their decimal text, as the game gives them). A serial site's
   * listeners run now, in the order they listened, each filter seeing the arguments as the one before left them and the
   * answer so far: { answer, args } (a filter's changed arguments; null when nothing came back). A worker site's are told
   * at the next frame: { answer: false, args: null }. With no listener the site is off. answer: the answer before the
   * mod's listeners (a row naming one of the game's sites: the rest of its chain's, kept when no listener answers).
   */
  reach(name, args = {}, { answer = false } = {}) {
    const s = this._sites.get(name);
    if (!s)
      throw new Error(`sites.reach: the mod's sites.toml has no site "${name}"`);
    const cbs = this._built(name) && s.shape !== "data" && !this._game.stopped ? this._live(name) : [];
    if (!cbs.length)
      return { answer: false, args: null, off: true };
    for (const a of s.args)
      if (!(a.name in args))
        throw new Error(`sites.reach: site "${name}" has the argument ${a.name}`);
    let wire = Object.fromEntries(s.args.map((a) => [a.name, typeof args[a.name] === "bigint" ? String(args[a.name])
      : args[a.name]]));
    if (s.thread === "worker") {
      if (this._queue.length >= RING)
        this.dropped += 1;
      else
        this._queue.push({ name, wire });
      return { answer: false, args: null };
    }
    let wrote = false;
    for (const cb of cbs) {
      const r = this._game._realmSite({ id: cb, args: wire, types: s.args.map((a) => [a.name, a.type]),
        draft: s.shape === "filter", answer: !!answer, where: `longshot/hooks listener of site ${name}` });
      if (!r || !r.args)
        continue;
      wire = r.args;
      wrote = true;
      if (s.answers && r.given)
        answer = !!r.answer;
    }
    if (!wrote)
      return { answer: s.answers && !!answer && !!s.engine, args: null };
    const back = Object.fromEntries(s.args.map((a) => [a.name, a.type === "u64" || a.type === "i64" ? BigInt(wire[a.name])
      : wire[a.name]]));
    return { answer: s.answers && !!answer, args: back };
  }

  // At the frame, after the actors' events: the worker visits recorded since, told (frozen) to each listener in turn
  _frame() {
    for (const v of this._queue.splice(0)) {
      const s = this._sites.get(v.name);
      if (this._game.stopped)
        continue;
      for (const cb of this._live(v.name))
        this._game._realmSite({ id: cb, args: v.wire, types: s.args.map((a) => [a.name, a.type]), draft: false,
          answer: false, where: `longshot/hooks listener of site ${v.name}` });
    }
  }

  _gone() {
    this._listeners.clear();
    this._values.clear();
    this._queue = [];
  }
}

/** A mod's sites.toml read as nx2/mod_sites.py checks it, as far as a listener sees: [{name, thread, shape, ...}] */
export function readSites(text) {
  const doc = parseToml(text);
  if (doc.format !== 1)
    throw new Error("sites.toml: format = 1 expected");
  const rows = doc.site ?? [];
  if (!Array.isArray(rows) || !rows.length || rows.length > 32)
    throw new Error("sites.toml: 1 to 32 [[site]] rows");
  const seen = new Set();
  return rows.map((r, i) => {
    const where = `sites.toml: site ${typeof r.name === "string" ? r.name : typeof r.site === "string" ? r.site : "#" + (i + 1)}`;
    if ("site" in r) {   // (one of the game's own sites, by name: its form is its definition's)
      const extra = Object.keys(r).filter((k) => !["site", "name", "doc"].includes(k));
      if (extra.length)
        throw new Error(`${where}: ${extra.join(", ")}: a row that names one of the game's sites holds only site, name and doc`);
      const name = r.name ?? r.site;
      if (typeof r.site !== "string" || !NAME.test(r.site) || typeof name !== "string" || !NAME.test(name) || seen.has(name))
        throw new Error(`${where}: site and name, dot-separated words, the name once`);
      seen.add(name);
      return { name, engine: r.site, thread: "worker", shape: "event", at: "entry", canReturn: false, rule: null, args: [],
        answers: false };
    }
    if (typeof r.name !== "string" || !NAME.test(r.name) || seen.has(r.name))
      throw new Error(`${where}: a name, dot-separated words, once`);
    seen.add(r.name);
    for (const k of ["function", "value", "kind", "module"])
      if (k in r)
        throw new Error(`${where}: ${k} is not for a mod's site (nx2/mod_sites.py)`);
    const at = r.at ?? "entry";
    if (!FORMS.includes(at))
      throw new Error(`${where}: at = "${at}": a mod's site is at ${FORMS.join(", ")}`);
    if (!["serial", "worker"].includes(r.thread) || !["event", "filter", "data"].includes(r.shape))
      throw new Error(`${where}: thread (serial, worker) and shape (event, filter, data)`);
    const canReturn = r.can_return === true;
    if (r.thread === "worker" && (r.shape === "filter" || (r.shape !== "data" && (canReturn || at === "branch" || at === "allow"))))
      throw new Error(`${where}: a worker site's listener is told at the next frame, so it cannot answer or filter`);
    if ((r.shape === "data") !== (r.rule !== undefined) || (r.rule !== undefined && !["mul_f32", "scale_f32"].includes(r.rule)))
      throw new Error(`${where}: a data rule is shape = "data" with rule mul_f32 or scale_f32`);
    const args = (r.args ?? []).map((a) => {
      const m = ARG.exec(a);
      if (!m || !TYPES[m[1]].includes(m[3]))
        throw new Error(`${where}: argument ${JSON.stringify(a)}: <register>:<type>:<name>`);
      return { reg: m[1], type: m[3], name: m[4] };
    });
    if (args.length > 8)
      throw new Error(`${where}: at most 8 arguments`);
    return { name: r.name, thread: r.thread, shape: r.shape, at, canReturn, rule: r.rule ?? null, args,
      answers: canReturn || at === "branch" || at === "allow" };
  });
}

/**
 * The TOML a site table uses (nx2/hooks.py reads it with Python's tomllib): comments, `key = value`, [[site]] and [table]
 * headers, strings ("..." with escapes, '...'), whole numbers (decimal, 0x hex, with _), booleans, arrays (over several
 * lines) and inline tables. Anything else is an error naming the line.
 */
export function parseToml(text) {
  const root = {};
  let table = root;
  let i = 0;
  let line = 1;
  const fail = (msg) => {
    throw new Error(`sites.toml line ${line}: ${msg}`);
  };
  const ws = (nl) => {
    for (;;) {
      const c = text[i];
      if (c === " " || c === "\t" || c === "\r")
        i++;
      else if (c === "#")
        while (i < text.length && text[i] !== "\n") i++;
      else if (nl && c === "\n") {
        i++;
        line++;
      } else
        return;
    }
  };
  const key = () => {
    if (text[i] === '"')
      return str();
    const m = /^[A-Za-z0-9_-]+/.exec(text.slice(i, i + 200));
    if (!m)
      fail("a key");
    i += m[0].length;
    return m[0];
  };
  const str = () => {
    const q = text[i++];
    let out = "";
    while (i < text.length && text[i] !== q) {
      if (text[i] === "\n")
        fail("a string ends on its line");
      if (q === '"' && text[i] === "\\") {
        const e = text[i + 1];
        const map = { n: "\n", t: "\t", r: "\r", '"': '"', "\\": "\\" };
        if (e in map) {
          out += map[e];
          i += 2;
        } else if (e === "u") {
          out += String.fromCharCode(parseInt(text.slice(i + 2, i + 6), 16));
          i += 6;
        } else
          fail("an escape this reader does not know");
      } else
        out += text[i++];
    }
    if (text[i] !== q)
      fail("an unterminated string");
    i++;
    return out;
  };
  const value = () => {
    const c = text[i];
    if (c === '"' || c === "'")
      return str();
    if (c === "[") {
      i++;
      const arr = [];
      for (;;) {
        ws(true);
        if (text[i] === "]") {
          i++;
          return arr;
        }
        arr.push(value());
        ws(true);
        if (text[i] === ",")
          i++;
        else if (text[i] !== "]")
          fail("a , or ] in an array");
      }
    }
    if (c === "{") {
      i++;
      const t = {};
      ws(false);
      if (text[i] === "}") {
        i++;
        return t;
      }
      for (;;) {
        ws(false);
        const k = key();
        ws(false);
        if (text[i++] !== "=")
          fail("= in an inline table");
        ws(false);
        t[k] = value();
        ws(false);
        if (text[i] === "}") {
          i++;
          return t;
        }
        if (text[i++] !== ",")
          fail("a , or } in an inline table");
      }
    }
    const m = /^(true|false|[+-]?0x[0-9a-fA-F_]+|[+-]?[0-9][0-9_]*)/.exec(text.slice(i, i + 64));
    if (!m)
      fail("a value (a string, a whole number, true, false, an array or an inline table)");
    i += m[0].length;
    if (m[0] === "true" || m[0] === "false")
      return m[0] === "true";
    const n = m[0].replace(/_/g, "");
    return n.includes("0x") ? (n.startsWith("-") ? -1 : 1) * parseInt(n.replace(/^[+-]?0x/, ""), 16) : parseInt(n, 10);
  };
  for (;;) {
    ws(true);
    if (i >= text.length)
      return root;
    if (text.startsWith("[[", i)) {
      i += 2;
      const k = key();
      if (!text.startsWith("]]", i))
        fail("]] after the table's name");
      i += 2;
      if (!Array.isArray(root[k] ?? []))
        fail(`${k} is not an array of tables`);
      (root[k] ??= []).push(table = {});
    } else if (text[i] === "[") {
      i++;
      const k = key();
      if (text[i++] !== "]")
        fail("] after the table's name");
      table = root[k] = {};
    } else {
      const k = key();
      ws(false);
      if (text[i++] !== "=")
        fail("= after a key");
      ws(false);
      if (k in table)
        fail(`${k} twice`);
      table[k] = value();
    }
    ws(false);
    if (i < text.length && text[i] !== "\n")
      fail("one key a line");
  }
}
