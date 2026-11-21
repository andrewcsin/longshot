// OoT Randomizer's rule language, parsed and compiled to closures.
//
// OoTR (MIT) writes each location's, event's and exit's rule as a Python expression ("is_adult and can_use(Hookshot)")
// and compiles it with its RuleParser. This is the same language and the same meaning, written for this mod: names
// are items (escaped: Progressive_Hookshot), helpers (LogicHelpers.json, macros with arguments substituted as text),
// settings and tricks (constants of the seed), OoTR's State functions (has_bottle, has_stones(n)...) or events (a
// capitalised name, or a quoted string); `here(rule)` and `at('Region', rule)` become events of a region (OoTR's
// subrules); `(Item, n)` is a count. Without entrance shuffle OoTR makes at_day, at_night and at_dampe_time true
// (its ensure_tod_access is off), and so does this.

export type Age = "child" | "adult";

/** What a compiled rule reads: the items held (escaped names, events among them) */
export interface RuleState {
  count: Record<string, number>;
}

export type Fn = (s: RuleState, age: Age) => boolean;
export type Rule = boolean | Fn;

type Node =
  | { k: "name"; id: string }
  | { k: "str"; v: string }
  | { k: "num"; v: number }
  | { k: "tuple"; a: Node; b: Node }
  | { k: "call"; f: string; args: Node[] }
  | { k: "sub"; id: string; key: Node }
  | { k: "cmp"; op: string; l: Node; r: Node }
  | { k: "not"; e: Node }
  | { k: "and"; es: Node[] }
  | { k: "or"; es: Node[] };

// ---- parsing ----

type Tok = { t: "name" | "str" | "num" | "op" | "end"; v: string };

function tokenize(src: string): Tok[] {
  const out: Tok[] = [];
  let i = 0;
  while (i < src.length) {
    const c = src[i];
    if (c === " " || c === "\t" || c === "\n" || c === "\r") { i++; continue; }
    if (/[A-Za-z_]/.test(c)) {
      let j = i + 1;
      while (j < src.length && /[A-Za-z_0-9]/.test(src[j])) j++;
      out.push({ t: "name", v: src.slice(i, j) });
      i = j;
      continue;
    }
    if (/[0-9.]/.test(c)) {
      let j = i + 1;
      while (j < src.length && /[0-9.]/.test(src[j])) j++;
      out.push({ t: "num", v: src.slice(i, j) });
      i = j;
      continue;
    }
    if (c === "'" || c === '"') {
      const j = src.indexOf(c, i + 1);
      if (j < 0) throw new Error(`unterminated string in rule: ${src}`);
      out.push({ t: "str", v: src.slice(i + 1, j) });
      i = j + 1;
      continue;
    }
    const two = src.slice(i, i + 2);
    if (two === "==" || two === "!=" || two === "<=" || two === ">=") { out.push({ t: "op", v: two }); i += 2; continue; }
    if ("()[],<>+-".includes(c)) { out.push({ t: "op", v: c }); i++; continue; }
    throw new Error(`unexpected '${c}' in rule: ${src}`);
  }
  out.push({ t: "end", v: "" });
  return out;
}

export function parse(src: string): Node {
  const toks = tokenize(src);
  let p = 0;
  const peek = () => toks[p];
  const isName = (v: string) => toks[p].t === "name" && toks[p].v === v;
  const isOp = (v: string) => toks[p].t === "op" && toks[p].v === v;
  const expect = (v: string) => {
    if (!isOp(v)) throw new Error(`expected '${v}' in rule: ${src}`);
    p++;
  };
  function or(): Node {
    const es = [and()];
    while (isName("or")) { p++; es.push(and()); }
    return es.length === 1 ? es[0] : { k: "or", es };
  }
  function and(): Node {
    const es = [not()];
    while (isName("and")) { p++; es.push(not()); }
    return es.length === 1 ? es[0] : { k: "and", es };
  }
  function not(): Node {
    if (isName("not")) { p++; return { k: "not", e: not() }; }
    return cmp();
  }
  function cmp(): Node {
    const l = primary();
    const t = peek();
    if (t.t === "op" && ["==", "!=", "<", ">", "<=", ">="].includes(t.v)) { p++; return { k: "cmp", op: t.v, l, r: primary() }; }
    if (isName("in")) { p++; return { k: "cmp", op: "in", l, r: primary() }; }
    if (isName("not") && toks[p + 1].t === "name" && toks[p + 1].v === "in") { p += 2; return { k: "cmp", op: "not in", l, r: primary() }; }
    return l;
  }
  function primary(): Node {
    const t = peek();
    if (t.t === "op" && t.v === "(") {
      p++;
      const a = or();
      if (isOp(",")) {
        p++;
        const b = or();
        expect(")");
        return { k: "tuple", a, b };
      }
      expect(")");
      return a;
    }
    if (t.t === "op" && t.v === "-") { p++; const n = primary(); if (n.k !== "num") throw new Error(`- before no number: ${src}`); return { k: "num", v: -n.v }; }
    if (t.t === "str") { p++; return { k: "str", v: t.v }; }
    if (t.t === "num") { p++; return { k: "num", v: Number(t.v) }; }
    if (t.t === "name") {
      p++;
      if (isOp("(")) {
        p++;
        const args: Node[] = [];
        while (!isOp(")")) {
          args.push(or());
          if (isOp(",")) p++;
        }
        p++;
        return { k: "call", f: t.v, args };
      }
      if (isOp("[")) {
        p++;
        const key = or();
        expect("]");
        return { k: "sub", id: t.v, key };
      }
      return { k: "name", id: t.v };
    }
    throw new Error(`unexpected end of rule: ${src}`);
  }
  const n = or();
  if (peek().t !== "end") throw new Error(`trailing text in rule: ${src}`);
  return n;
}

// ---- compiling ----

/** OoTR's escape_name: spaces to _, and ' ( ) [ ] - dropped */
export function esc(name: string): string {
  return name.replace(/ /g, "_").replace(/['()[\]-]/g, "");
}

export interface CompileHost {
  /** helpers: name -> [parameters, body] */
  helpers: Map<string, [string[], string]>;
  /** solver items by escaped name -> display name */
  items: Map<string, string>;
  /** constants (settings, tricks, world facts) by name */
  consts: Map<string, unknown>;
  /** an event named for a subrule of a region (here/at): returns the event's escaped name */
  subrule(region: string, key: string, node: Node): string;
  /** OoTR's State functions with arguments resolved */
  stateCall(name: string, args: unknown[]): Rule | null;
  /** a name this does not know (glitch settings of OoTR's other logics): false, told once */
  unknown(name: string): void;
  /** whether the night-token rule applies to the spot being compiled */
  nightTokenRule(): boolean;
}

export interface Spot {
  region: string;
  type: string;
}

const EVENT = /^[A-Z]\w+$/;
const STATE_FNS = new Set(["has_bottle", "had_night_start", "has_stones", "has_medallions", "has_dungeon_rewards", "has_hearts",
  "has_ocarina_buttons", "can_live_dmg", "has_soul", "has_all_notes_for_song", "region_has_shortcuts", "guarantee_hint"]);

type Val = { c: unknown } | { d: (s: RuleState, age: Age) => unknown };

/** every item (or event) a compiled rule asks for, with the largest count asked: what the fill counts as progression */
export const REFERENCED = new Map<string, number>();

function has(id: string, n = 1): Fn {
  if ((REFERENCED.get(id) ?? 0) < n) REFERENCED.set(id, n);
  return n === 1 ? (s) => (s.count[id] ?? 0) >= 1 : (s) => (s.count[id] ?? 0) >= n;
}

function and(rs: Rule[]): Rule {
  const fs: Fn[] = [];
  for (const r of rs) {
    if (r === false) return false;
    if (r !== true) fs.push(r);
  }
  if (!fs.length) return true;
  if (fs.length === 1) return fs[0];
  if (fs.length === 2) { const [a, b] = fs; return (s, g) => a(s, g) && b(s, g); }
  return (s, g) => { for (const f of fs) if (!f(s, g)) return false; return true; };
}

function or(rs: Rule[]): Rule {
  const fs: Fn[] = [];
  for (const r of rs) {
    if (r === true) return true;
    if (r !== false) fs.push(r);
  }
  if (!fs.length) return false;
  if (fs.length === 1) return fs[0];
  if (fs.length === 2) { const [a, b] = fs; return (s, g) => a(s, g) || b(s, g); }
  return (s, g) => { for (const f of fs) if (f(s, g)) return true; return false; };
}

function truthy(v: unknown): boolean {
  if (Array.isArray(v)) return v.length > 0;
  return !!v;
}

export class Compiler {
  private cache = new Map<string, Node>();
  constructor(private host: CompileHost) {}

  private parsed(src: string): Node {
    let n = this.cache.get(src);
    if (!n) { n = parse(src); this.cache.set(src, n); }
    return n;
  }

  compile(src: string, spot: Spot): Rule {
    return this.rule(this.parsed(src), spot, 0);
  }

  compileNode(node: Node, spot: Spot): Rule {
    return this.rule(node, spot, 0);
  }

  private macro(name: string, args: Node[], spot: Spot, depth: number): Rule {
    const [params, body] = this.host.helpers.get(name)!;
    if (params.length !== args.length) throw new Error(`${name} takes ${params.length} arguments, not ${args.length}`);
    let text = body;
    params.forEach((param, i) => {
      const a = args[i];
      const val = a.k === "name" ? a.id : a.k === "str" ? `'${a.v}'` : a.k === "num" ? String(a.v) : null;
      if (val === null) throw new Error(`${name}: an argument that is not a name or a constant`);
      text = text.replace(new RegExp(`\\b${param}\\b`, "g"), val);
    });
    return this.rule(this.parsed(text), spot, depth + 1);
  }

  private rule(n: Node, spot: Spot, depth: number): Rule {
    if (depth > 64) throw new Error("rules nested too deep (a helper calling itself?)");
    const h = this.host;
    switch (n.k) {
      case "and": return and(n.es.map((e) => this.rule(e, spot, depth)));
      case "or": return or(n.es.map((e) => this.rule(e, spot, depth)));
      case "not": {
        const r = this.rule(n.e, spot, depth);
        if (typeof r === "boolean") return !r;
        return (s, g) => !r(s, g);
      }
      case "str": return has(esc(n.v));
      case "num": return n.v !== 0;
      case "tuple": {
        const item = n.a.k === "name" ? n.a.id : n.a.k === "str" ? esc(n.a.v) : null;
        if (!item) throw new Error("a count's first value is an item");
        let count: unknown = n.b.k === "num" ? n.b.v : n.b.k === "name" ? h.consts.get(n.b.id) : null;
        if (typeof count !== "number") throw new Error(`a count's second value is a number: ${JSON.stringify(n.b)}`);
        return count <= 0 ? true : has(item, count);
      }
      case "name": return this.name(n.id, spot, depth);
      case "sub": {
        const base = h.consts.get(n.id) as Record<string, unknown> | undefined;
        const key = n.key.k === "name" ? n.key.id.replace(/_/g, " ") : n.key.k === "str" ? n.key.v : "";
        return truthy(base?.[key]);
      }
      case "cmp": return this.cmp(n, spot, depth);
      case "call": return this.call(n, spot, depth);
    }
  }

  private name(id: string, spot: Spot, depth: number): Rule {
    const h = this.host;
    if (id === "True") return true;
    if (id === "False") return false;
    if (id === "at_day" || id === "at_dampe_time") return true;
    if (id === "at_night") return h.nightTokenRule() && spot.type === "GS Token" ? this.compile("can_play(Suns_Song)", spot) : true;
    if (h.helpers.has(id)) {
      if (h.helpers.get(id)![0].length) throw new Error(`${id} needs arguments`);
      return this.macro(id, [], spot, depth);
    }
    if (h.items.has(id)) return has(id);
    if (h.consts.has(id)) return truthy(h.consts.get(id));
    if (STATE_FNS.has(id)) {
      const r = h.stateCall(id, []);
      if (r === null) throw new Error(`no state function ${id}`);
      return r;
    }
    if (EVENT.test(id)) return has(id);
    h.unknown(id);
    return false;
  }

  private val(n: Node, spot: Spot, depth: number): Val {
    const h = this.host;
    if (n.k === "str") return { c: n.v };
    if (n.k === "num") return { c: n.v };
    if (n.k === "name") {
      if (n.id === "age") return { d: (_s, g) => g };
      if (n.id === "True") return { c: true };
      if (n.id === "False") return { c: false };
      if (h.consts.has(n.id)) return { c: h.consts.get(n.id) };
      if (h.items.has(n.id)) return { c: h.items.get(n.id) };   // (OoTR's escape_or_string: an item's name)
      if (!h.helpers.has(n.id) && !STATE_FNS.has(n.id)) return { c: n.id.replace(/_/g, " ") };
    }
    const r = this.rule(n, spot, depth);
    return typeof r === "boolean" ? { c: r } : { d: r };
  }

  private cmp(n: Extract<Node, { k: "cmp" }>, spot: Spot, depth: number): Rule {
    const h = this.host;
    // OoTR's fast check: two names that are neither settings nor world facts compare as names (can_use's item == Bow)
    if (n.op === "==" && n.l.k === "name" && n.r.k === "name" && n.l.id !== "age" && n.r.id !== "age"
        && !h.consts.has(n.l.id) && !h.consts.has(n.r.id))
      return n.l.id === n.r.id;
    const l = this.val(n.l, spot, depth), r = this.val(n.r, spot, depth);
    const op = (a: unknown, b: unknown): boolean => {
      switch (n.op) {
        case "==": return a === b;
        case "!=": return a !== b;
        case "<": return (a as number) < (b as number);
        case ">": return (a as number) > (b as number);
        case "<=": return (a as number) <= (b as number);
        case ">=": return (a as number) >= (b as number);
        case "in": return Array.isArray(b) ? b.includes(a) : typeof b === "string" ? b.includes(String(a)) : false;
        case "not in": return Array.isArray(b) ? !b.includes(a) : typeof b === "string" ? !b.includes(String(a)) : true;
      }
      return false;
    };
    if ("c" in l && "c" in r) return op(l.c, r.c);
    const lf = "c" in l ? () => l.c : l.d, rf = "c" in r ? () => r.c : r.d;
    return (s, g) => op(lf(s, g), rf(s, g));
  }

  private call(n: Extract<Node, { k: "call" }>, spot: Spot, depth: number): Rule {
    const h = this.host;
    if (n.f === "at") {
      const target = n.args[0];
      if (!target || target.k !== "str" || !n.args[1]) throw new Error("at() takes a region's name and a rule");
      return has(h.subrule(target.v, JSON.stringify(n.args[1]), n.args[1]));
    }
    if (n.f === "here") {
      if (!n.args[0]) throw new Error("here() takes a rule");
      return has(h.subrule(spot.region, JSON.stringify(n.args[0]), n.args[0]));
    }
    if (n.f === "at_day" || n.f === "at_dampe_time") return true;
    if (n.f === "at_night") return this.name("at_night", spot, depth);
    if (h.helpers.has(n.f)) return this.macro(n.f, n.args, spot, depth);
    if (STATE_FNS.has(n.f)) {
      const args = n.args.map((a) => {
        if (a.k === "name") {
          if (h.consts.has(a.id)) return h.consts.get(a.id);
          if (h.helpers.has(a.id)) return this.rule(a, spot, depth);
          if (h.items.has(a.id)) return h.items.get(a.id);
          if (a.id === "True") return true;
          if (a.id === "False") return false;
          return a.id.replace(/_/g, " ");
        }
        if (a.k === "str" || a.k === "num") return a.v;
        return this.rule(a, spot, depth);
      });
      const r = h.stateCall(n.f, args);
      if (r === null) throw new Error(`no state function ${n.f}`);
      return r;
    }
    throw new Error(`unknown function ${n.f}`);
  }
}

export { and as allOf, or as anyOf, has as hasRule };
export type { Node as RuleNode };
