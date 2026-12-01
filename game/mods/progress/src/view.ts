// The Progress window's rules, apart from its drawing (main.tsx): the catalogue (data/catalogue.tsv, the one the
// modtool ops read too, game/crates/progress), the lines' state from the game's values, and the list the window shows.
// Pure, so the tests run it alone.
//
// The list is the launcher's Progress page's: the story's next steps first, then area by area (the area Link is in
// first, then those with something feasible, then the story's order), each area's lines by kind, what is done or
// feasible first. What it shows is one choice of three (Show: what is feasible now, what is left, or all of the game
// with what is done); the first two stop at the current chapter. Each line's value cell says the one thing to know
// about it, by what it is (cell()).

/** A test of the save: how the catalogue tells a line is done, or what it needs */
export type Test =
  | { k: "bool"; flag: string; dflt: number }
  | { k: "enum"; flag: string; dflt: number; end: number }
  | { k: "min"; flag: string; dflt: number; n: number }
  | { k: "oneof"; flag: string; dflt: number; values: number[] }
  | { k: "key"; ids: string[] }
  | { k: "not"; test: Test }
  | { k: "any"; tests: Test[] }
  | { k: "never" };

/** A line of the catalogue */
export interface Line {
  chapter: number;
  place: string;
  /** French, English (empty: the French) */
  name: [string, string];
  /** "reward║needs║detail", French and English */
  note: [string, string];
  area: string;
  kind: string;
  test: Test;
  /** Paths (one is enough), each a list of requirements (all needed), each a choice of tests */
  needs: Test[][][];
}

export interface Catalogue {
  chapters: [string, string][];
  places: Map<string, [string, string]>;
  lines: Line[];
  /** Every flag a test reads, once: what flags.getMany is asked */
  flags: string[];
  /** Every placement id a test reads, once (16 hex digits): what flags.placements is asked */
  ids: string[];
}

/** A name's MurmurHash3 (x86, 32 bits, seed 0): how the game keys its enum values */
export function hash(name: string): number {
  const b = utf8(name);
  const mix = (k: number): number => Math.imul(rotl(Math.imul(k, 0xcc9e2d51), 15), 0x1b873593);
  let h = 0;
  const whole = b.length - (b.length % 4);
  for (let i = 0; i < whole; i += 4) {
    h ^= mix(b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24));
    h = (Math.imul(rotl(h, 13), 5) + 0xe6546b64) | 0;
  }
  let k = 0;
  for (let j = b.length - 1; j >= whole; j--)
    k = (k << 8) | b[j];
  if (b.length > whole)
    h ^= mix(k);
  h ^= b.length;
  h ^= h >>> 16;
  h = Math.imul(h, 0x85ebca6b);
  h ^= h >>> 13;
  h = Math.imul(h, 0xc2b2ae35);
  return (h ^ (h >>> 16)) >>> 0;
}

/** A string's UTF-8 bytes (the mods' runtime has no TextEncoder) */
function utf8(s: string): number[] {
  const out: number[] = [];
  for (const ch of s) {
    const c = ch.codePointAt(0) ?? 0;
    if (c < 0x80)
      out.push(c);
    else if (c < 0x800)
      out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
    else if (c < 0x10000)
      out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    else
      out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
  }
  return out;
}

function rotl(x: number, r: number): number {
  return (x << r) | (x >>> (32 - r));
}

/** A value of the catalogue: a number, or a name read as its hash */
function value(token: string | undefined): number {
  if (!token)
    throw new Error("a name or a number was expected");
  return /^\d+$/.test(token) ? Number(token) : hash(token);
}

/** A placement key as flags.placements takes it */
function hex(key: bigint): string {
  return key.toString(16).padStart(16, "0");
}

/** "bool F D", "enum F D END", "min F D N", "oneof F D V…", "gs ID" (its key or the key + 2), "key ID", "not TEST",
 *  "TEST/TEST" (either); anything else is never done */
function readTest(text: string): Test {
  if (text.startsWith("not "))
    return { k: "not", test: readTest(text.slice(4)) };
  if (text.includes("/"))
    return { k: "any", tests: text.split("/").map(readTest) };
  const t = text.split(" ");
  switch (t[0]) {
    case "bool": return { k: "bool", flag: t[1], dflt: value(t[2]) };
    case "enum": return { k: "enum", flag: t[1], dflt: value(t[2]), end: value(t[3]) };
    case "min": return { k: "min", flag: t[1], dflt: value(t[2]), n: value(t[3]) };
    case "oneof": return { k: "oneof", flag: t[1], dflt: value(t[2]), values: t.slice(3).map(value) };
    case "gs": return { k: "key", ids: [hex(BigInt(t[1])), hex(BigInt(t[1]) + 2n)] };
    case "key": return { k: "key", ids: [hex(BigInt(t[1]))] };
    default: return { k: "never" };
  }
}

/** Reads the catalogue whole (catalogueSteps run to its end) */
export function readCatalogue(text: string): Catalogue {
  const steps = catalogueSteps(text);
  for (;;) {
    const r = steps.next();
    if (r.done)
      return r.value;
  }
}

/** Reads the catalogue a part at a time: it yields after every `every` lines, so a caller spreads it over frames (the
 *  whole of it takes more than a callback's 5 ms of CPU in the game). "#chapter" and "#place" lines, then one line per
 *  thing to do (chapter, place, name, note, test, needs, English name, English note, area, kind, ...) */
export function* catalogueSteps(text: string, every = 40): Generator<void, Catalogue> {
  const c: Catalogue = { chapters: [], places: new Map(), lines: [], flags: [], ids: [] };
  const flags = new Set<string>(), ids = new Set<string>();
  const seen = (t: Test): void => {
    if (t.k === "not")
      seen(t.test);
    else if (t.k === "any")
      t.tests.forEach(seen);
    else if (t.k === "key")
      t.ids.forEach((i) => ids.add(i));
    else if (t.k !== "never")
      flags.add(t.flag);
  };
  for (const [n, row] of text.split("\n").entries()) {
    if (n > 0 && n % every === 0)
      yield;
    const col = row.split("\t");
    try {
      if (col[0] === "")
        continue;
      if (col[0] === "#chapter")
        c.chapters.push([col[2] ?? "", col[3] ?? ""]);
      else if (col[0] === "#place")
        c.places.set(col[1], [col[2] ?? "", col[3] ?? ""]);
      else if (!col[0].startsWith("#")) {
        const needs = (col[5] ?? "").split("|").filter((p) => p !== "")
          .map((path) => path.split(";").map((need) => need.split("/").map(readTest)));
        const line: Line = {
          chapter: Number(col[0]),
          place: col[1],
          name: [col[2] ?? "", col[6] ?? ""],
          note: [col[3] ?? "", col[7] ?? ""],
          area: col[8] || col[1],
          kind: col[9] || "chest",
          test: readTest(col[4] ?? ""),
          needs,
        };
        seen(line.test);
        needs.flat(2).forEach(seen);
        c.lines.push(line);
      }
    } catch (e) {
      throw new Error(`catalogue line ${n + 1}: ${(e as Error).message}`);
    }
  }
  if (c.lines.length === 0 || c.chapters.length === 0)
    throw new Error("empty catalogue");
  c.flags = [...flags];
  c.ids = [...ids];
  return c;
}

/** What the game says now: each flag's value (null: the game has none, so the test's default) and each placement's
 *  done flag (null: not known, so not done), in the catalogue's order */
export interface Values {
  flags: Map<string, number | null>;
  ids: Map<string, boolean | null>;
}

export function check(t: Test, v: Values): boolean {
  const of = (flag: string, dflt: number): number => v.flags.get(flag) ?? dflt;
  switch (t.k) {
    case "bool": return of(t.flag, t.dflt) !== 0;
    // (an enum's value is the hash of its name, a whole number the game gives as such)
    case "enum": return of(t.flag, t.dflt) >>> 0 === t.end;
    case "min": return of(t.flag, t.dflt) >= t.n;
    case "oneof": return t.values.includes(of(t.flag, t.dflt) >>> 0);
    case "key": return t.ids.some((i) => v.ids.get(i) === true);
    case "not": return !check(t.test, v);
    case "any": return t.tests.some((x) => check(x, v));
    default: return false;
  }
}

/** A line's state now */
export interface State {
  done: boolean;
  /** Feasible now (done or not): one of its paths has every requirement met */
  feasible: boolean;
}

export function stateOf(l: Line, v: Values): State {
  return {
    done: check(l.test, v),
    feasible: l.needs.length === 0 || l.needs.some((path) => path.every((need) => need.some((t) => check(t, v)))),
  };
}

/** The kinds of lines, in the order an area shows them (the catalogue's keys) */
export const KINDS = ["story", "quest", "minigame", "trade", "chest", "heart", "fairy", "bean", "poe", "skulltula"];
/** The game's areas in the order the story reaches them (one unknown goes last) */
export const AREA_ORDER = [
  "KokiriForest", "InsideTheDekuTree", "LostWood", "SacredForestMeadow", "HyruleField", "LonLonRanch", "Market",
  "HyruleCastle", "KakarikoVillage", "Graveyard", "DeathMountainTrail", "GoronCity", "DodongoCavern",
  "DeathMountainCrater", "ZoraRiver", "ZoraDomain", "ZoraFountain", "InsideJabuJabuBelly", "LakeHylia", "TimeTemple",
  "ForestTemple", "BossRush", "FireTemple", "IceCavern", "WaterTemple", "BottomOfTheWell", "ShadowTemple",
  "GerudoValley", "GerudoFortress", "GerudoTrainingGround", "HountedWasteland", "DesertColossus", "SpiritTemple",
  "GanonCastle", "InsideGanonCastle",
];

const rank = (list: string[], key: string): number => {
  const i = list.indexOf(key);
  return i < 0 ? list.length : i;
};

/** The area Link is in: the map's name to its first "_"; inside Hyrule Field, Lake Hylia or Lon Lon Ranch when the
 *  game's last saved place says so (the map holds both) */
export function areaOf(map: string | null, savedPlace: string | null): string {
  const area = (map ?? "").split("_")[0];
  if (area === "HyruleField" && (savedPlace === "LakeHylia" || savedPlace === "LonLonRanch"))
    return savedPlace;
  return area;
}

/** What the list shows */
export const SHOWS = ["feasible", "left", "all"] as const;
export type Show = (typeof SHOWS)[number];

/** A row of the list: a heading (the story's: area "", or an area's) or a line (an index of the catalogue's lines) */
export type Row = { heading: string } | { line: number };

/** The current chapter: the first whose story is not done (the last when all is) */
export function current(c: Catalogue, states: State[]): number {
  for (let ch = 0; ch < c.chapters.length; ch++)
    if (c.lines.some((l, i) => l.chapter === ch && l.place === "Story" && !states[i].done))
      return ch;
  return Math.max(0, c.chapters.length - 1);
}

/** Lines done, feasible (and not done), all: of the whole catalogue, or of an area ("" the story's), within what is
 *  shown's chapters */
export function counts(c: Catalogue, states: State[], show: Show, area?: string): { done: number; feasible: number; total: number } {
  const cur = current(c, states);
  const k = { done: 0, feasible: 0, total: 0 };
  c.lines.forEach((l, i) => {
    if (area !== undefined && (l.place === "Story" ? area !== "" : area !== l.area))
      return;
    if (area !== undefined && show !== "all" && l.chapter > cur)
      return;
    k.done += states[i].done ? 1 : 0;
    k.feasible += states[i].feasible && !states[i].done ? 1 : 0;
    k.total++;
  });
  return k;
}

/** The list as shown */
export function rows(c: Catalogue, states: State[], show: Show, here: string): Row[] {
  const out: Row[] = [];
  const cur = current(c, states);
  const inScope = (i: number): boolean => show === "all" || c.lines[i].chapter <= cur;
  const shown = (i: number): boolean =>
    inScope(i) && (show === "all" || (show === "left" ? !states[i].done : states[i].feasible && !states[i].done));
  // (the story: its next two steps not done, what is feasible first)
  const story = c.lines.map((_, i) => i).filter((i) => c.lines[i].place === "Story" && inScope(i) && !states[i].done)
    .sort((a, b) => Number(!states[a].feasible) - Number(!states[b].feasible) || c.lines[a].chapter - c.lines[b].chapter)
    .slice(0, 2);
  if (story.length) {
    out.push({ heading: "" });
    story.forEach((line) => out.push({ line }));
  }
  // (the areas, Link's first, then those with something feasible, then the story's order)
  const areas = new Map<string, { feasible: number; lines: number[] }>();
  c.lines.forEach((l, i) => {
    if (l.place === "Story" || !inScope(i))
      return;
    const a = areas.get(l.area) ?? { feasible: 0, lines: [] };
    areas.set(l.area, a);
    a.feasible += states[i].feasible && !states[i].done ? 1 : 0;
    if (shown(i))
      a.lines.push(i);
  });
  const order = [...areas.entries()].sort(([x, a], [y, b]) =>
    Number(x !== here) - Number(y !== here) || Number(a.feasible === 0) - Number(b.feasible === 0)
    || rank(AREA_ORDER, x) - rank(AREA_ORDER, y));
  for (const [key, a] of order) {
    if (!a.lines.length)
      continue;
    const open = (i: number): number => Number(!(states[i].done || states[i].feasible));
    a.lines.sort((i, j) => rank(KINDS, c.lines[i].kind) - rank(KINDS, c.lines[j].kind) || open(i) - open(j)
      || c.lines[i].chapter - c.lines[j].chapter);
    out.push({ heading: key });
    a.lines.forEach((line) => out.push({ line }));
  }
  return out;
}

/** A line's texts in the language shown: 0 French, 1 English (the French when the English is empty) */
export function text(pair: [string, string], lang: 0 | 1): string {
  return lang === 1 && pair[1] ? pair[1] : pair[0];
}

/** Reward, needs, detail (a note without ║ is all detail) */
export function parts(l: Line, lang: 0 | 1): [string, string, string] {
  const p = text(l.note, lang).split("║");
  return p.length >= 3 ? [p[0], p[1], p.slice(2).join("║")] : ["", "", p[0] ?? ""];
}

/** What a value cell says, and how it reads */
export interface Cell {
  tone: "plain" | "missing" | "done";
  text: string;
}

const SELF_NAMED = ["heart", "skulltula", "fairy", "bean", "poe"];

/** The reward when the line's name does not say it already */
export function reward(l: Line, lang: 0 | 1): string {
  const r = parts(l, lang)[0];
  if (SELF_NAMED.includes(l.kind))
    return "";
  return !r || text(l.name, lang).toLowerCase().includes(r.toLowerCase()) ? "" : r;
}

const capital = (s: string): string => s ? s[0].toUpperCase() + s.slice(1) : s;
const join = (p: string[]): string => p.filter((x) => x).join(" · ");
/** The first of two ways ("A · ou B", "A or B") */
const firstWay = (s: string): string => s.split(/ · ou | ou | · or | or /)[0];
/** Night, when the detail asks for it (what is there by day is there at night too) */
const moment = (d: string): string => ["la nuit", "de nuit", "at night"].find((n) => d.toLowerCase().includes(n)) ?? "";
/** The first price in the detail */
const cost = (d: string): string => /(\d+ (?:rubis|rupees))/.exec(d)?.[1] ?? "";
/** The detail to its first ':', ';' or '(' */
const firstClause = (d: string): string => d.split(/[:;(]/)[0].trimEnd();

/** The value cell's one thing to know, by what the line is: done; not feasible yet, what it needs (its first way) or
 *  that it comes later in the story; a chest's, a side quest's, a minigame's or the story's reward; for the rest, what
 *  it takes (what to bring, the night, the price), else the start of how to do it */
export function cell(l: Line, s: State, lang: 0 | 1, words: { done: string; later: string }): Cell {
  if (s.done)
    return { tone: "done", text: words.done };
  const [, needs, detail] = parts(l, lang);
  if (!s.feasible)
    return { tone: "missing", text: needs ? capital(firstWay(needs)) : words.later };
  const when = moment(detail), price = cost(detail), r = reward(l, lang);
  if (r && (rank(KINDS, l.kind) <= rank(KINDS, "minigame") || l.kind === "chest"))
    return { tone: "plain", text: capital(join([r, when])) };
  const how = join([needs, when, price]);
  return { tone: "plain", text: capital(how || firstClause(detail)) };
}
