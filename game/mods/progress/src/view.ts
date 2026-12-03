// The Progress window's rules, apart from its drawing (main.tsx): the catalogue (data/catalogue.tsv, the one the
// modtool ops read too, game/crates/progress), the lines' state from the game's values, and the list the window shows.
// Pure, so the tests run it alone.
//
// The list is the launcher's Progress page's: the story's next steps first, then area by area (the area Link is in
// first, then those with something feasible, then the story's order), each area's lines by kind, what is done or
// feasible first. What it shows is one choice of three (Show: what is feasible now, what is left, or all of the game
// with what is done); the first two stop at the current chapter. Each line's value cell says the one thing to know
// about it, by what it is (cell()).

import type { IconName } from "longshot/ui";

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
  /** What it gives: a key of REWARDS (column 12; "other" when left empty or unknown) */
  reward: string;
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
/** The names' hashes already worked out: the catalogue names the same enum values many times */
const hashes = new Map<string, number>();

function value(token: string | undefined): number {
  if (!token)
    throw new Error("a name or a number was expected");
  if (/^\d+$/.test(token))
    return Number(token);
  let h = hashes.get(token);
  if (h === undefined) {
    h = hash(token);
    hashes.set(token, h);
  }
  return h;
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
          reward: REWARDS.includes(col[11]) ? col[11] : "other",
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

// (check and stateOf run for every line at each change of the game's values: plain loops, no closures, which the
// interpreter runs about twice as fast)
export function check(t: Test, v: Values): boolean {
  switch (t.k) {
    case "bool": return (v.flags.get(t.flag) ?? t.dflt) !== 0;
    // (an enum's value is the hash of its name, a whole number the game gives as such)
    case "enum": return (v.flags.get(t.flag) ?? t.dflt) >>> 0 === t.end;
    case "min": return (v.flags.get(t.flag) ?? t.dflt) >= t.n;
    case "oneof": return t.values.includes((v.flags.get(t.flag) ?? t.dflt) >>> 0);
    case "key":
      for (const i of t.ids)
        if (v.ids.get(i) === true)
          return true;
      return false;
    case "not": return !check(t.test, v);
    case "any":
      for (const x of t.tests)
        if (check(x, v))
          return true;
      return false;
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
  return { done: check(l.test, v), feasible: l.needs.length === 0 || l.needs.some((path) => pathMet(path, v)) };
}

/** Every need of a path met: one of its tests passes */
function pathMet(path: Test[][], v: Values): boolean {
  for (const need of path) {
    let met = false;
    for (const t of need)
      if (check(t, v)) {
        met = true;
        break;
      }
    if (!met)
      return false;
  }
  return true;
}

/** The kinds of lines, in the order an area shows them (the catalogue's keys) */
export const KINDS = ["story", "quest", "minigame", "trade", "chest", "heart", "fairy", "bean", "poe", "skulltula"];
/** The kinds of reward the window filters by (the catalogue's keys); the last takes what no other fits */
export const REWARDS = ["item", "heart", "skulltula", "fairy", "rupees", "dungeon", "upgrade", "other"];
/** Their names, in English (the window's strings translate them) */
export const REWARD_NAMES: Record<string, string> = {
  item: "One-off items", heart: "Pieces of Heart and containers", skulltula: "Gold Skulltulas", fairy: "Great Fairy gifts",
  rupees: "Rupees", dungeon: "Keys and dungeon items", upgrade: "Ammo and upgrades", other: "Everything else",
};
/** The kinds' names, in English, as an area's groups head them */
export const KIND_NAMES: Record<string, string> = {
  story: "Story", quest: "Side quests", minigame: "Minigames", trade: "Trades", chest: "Chests",
  heart: "Pieces of Heart", fairy: "Great Fairies", bean: "Magic beans", poe: "Big Poes", skulltula: "Gold Skulltulas",
};

/** Each kind's built-in icon (longshot/ui's Icon names) */
export const KIND_ICONS: Record<string, IconName> = {
  story: "flag", quest: "flag", minigame: "clock", trade: "rupee", chest: "key", heart: "heart", fairy: "plus",
  bean: "dot", poe: "eye", skulltula: "star",
};

/** The placement ids (16 hex digits) of the things a line's test reads, where the world has them: a placement's done
 *  key, a Gold Skulltula's, a chest's IsTreasureBoxOpen flag (named by its placement's id) */
const placementCache = new WeakMap<Line, string[]>();

export function placementIds(l: Line): string[] {
  const kept = placementCache.get(l);
  if (kept)
    return kept;
  const out: string[] = [];
  const walk = (t: Test): void => {
    if (t.k === "key")
      out.push(...t.ids); // a Gold Skulltula's placement is its second id (+2), not the first
    else if (t.k === "any")
      t.tests.forEach(walk);
    else if (t.k === "bool") {
      const chest = /^IsTreasureBoxOpen\.(\d+)$/.exec(t.flag);
      if (chest)
        out.push(hex(BigInt(chest[1])));
    }
  };
  walk(l.test);
  placementCache.set(l, out);
  return out;
}

/** The lines worth a mark in the world now: feasible, not done, with a placement in `positions` (by its id); at most
 *  `max`, the nearest to `from` first when it is known */
export function marks(c: Catalogue, states: State[], positions: ReadonlyMap<string, [number, number, number]>,
  from: [number, number, number] | null, max: number): { line: number; at: [number, number, number] }[] {
  // (each one's distance worked out once, not at every comparison of the sort)
  const out: { line: number; at: [number, number, number]; d: number }[] = [];
  for (let i = 0; i < c.lines.length; i++) {
    if (states[i].done || !states[i].feasible)
      continue;
    for (const id of placementIds(c.lines[i])) {
      const at = positions.get(id);
      if (at) {
        out.push({ line: i, at, d: from ? (at[0] - from[0]) ** 2 + (at[1] - from[1]) ** 2 + (at[2] - from[2]) ** 2 : 0 });
        break;
      }
    }
  }
  if (from)
    out.sort((a, b) => a.d - b.d);
  return out.slice(0, max).map(({ line, at }) => ({ line, at }));
}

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

/** The areas the map Hyrule Field holds */
const IN_FIELD = new Set(["HyruleField", "LakeHylia", "LonLonRanch"]);

/** Of the lines of Hyrule Field's areas placed in `positions` (the map's), the area of the one nearest `at`: the game
 *  keeps no place of Link's to read inside the field (its own place volumes only show a banner, the ranch's at its
 *  gate), so its lines tell the lake, the ranch and the field apart */
export function nearestArea(c: Catalogue, positions: ReadonlyMap<string, [number, number, number]>,
  at: [number, number, number]): string | null {
  let best = Infinity, area: string | null = null;
  for (const l of c.lines) {
    if (!IN_FIELD.has(l.place))
      continue;
    for (const id of placementIds(l)) {
      const p = positions.get(id);
      if (!p)
        continue;
      const d = (p[0] - at[0]) ** 2 + (p[1] - at[1]) ** 2 + (p[2] - at[2]) ** 2;
      if (d < best) {
        best = d;
        area = l.place;
      }
    }
  }
  return area;
}

/** The area Link is in: the map's name to its first "_"; inside Hyrule Field, the area of the nearest line (`near`,
 *  nearestArea's), else Lake Hylia or Lon Lon Ranch when the game's last saved place says so (the map holds both) */
export function areaOf(map: string | null, savedPlace: string | null, near: string | null = null): string {
  const area = (map ?? "").split("_")[0];
  if (area === "HyruleField" && near)
    return near;
  if (area === "HyruleField" && (savedPlace === "LakeHylia" || savedPlace === "LonLonRanch"))
    return savedPlace;
  return area;
}

/** What the list shows */
export const SHOWS = ["feasible", "left", "all"] as const;
export type Show = (typeof SHOWS)[number];

/** The current chapter: the first whose story is not done (the last when all is) */
export function current(c: Catalogue, states: State[]): number {
  for (let ch = 0; ch < c.chapters.length; ch++)
    if (c.lines.some((l, i) => l.chapter === ch && l.place === "Story" && !states[i].done))
      return ch;
  return Math.max(0, c.chapters.length - 1);
}

/** The story, as the atlas's first entry is keyed */
export const STORY = "Story";

/** An entry of the atlas's list of areas: the story first, then the areas in the story's order */
export interface Zone {
  key: string;
  done: number;
  /** Feasible now and not done */
  feasible: number;
  total: number;
}

/** The atlas's list: the story, then every area of the catalogue in the story's order (its lines whatever the choice
 *  of what is shown, so its counts and bars do not move with it) */
export function zones(c: Catalogue, states: State[]): Zone[] {
  const by = new Map<string, Zone>();
  c.lines.forEach((l, i) => {
    const key = l.place === STORY ? STORY : l.area;
    const z = by.get(key) ?? { key, done: 0, feasible: 0, total: 0 };
    by.set(key, z);
    z.total++;
    if (states[i].done)
      z.done++;
    else if (states[i].feasible)
      z.feasible++;
  });
  return [...by.values()].sort((a, b) => Number(b.key === STORY) - Number(a.key === STORY)
    || rank(AREA_ORDER, a.key) - rank(AREA_ORDER, b.key));
}

/** One kind's lines in an area, as shown */
export interface Group {
  kind: string;
  /** Of the kind's lines in the area, whatever is shown */
  done: number;
  total: number;
  lines: number[];
}

/** An area's lines (STORY: the story's) as shown, kind by kind: what is feasible first, then what is not yet, then what
 *  is done; the rewards switched off left out. "feasible" and "left" stop at the current chapter */
export function groups(c: Catalogue, states: State[], zone: string, show: Show, rewardsOff: ReadonlySet<string>): Group[] {
  const cur = current(c, states);
  const by = new Map<string, Group>();
  c.lines.forEach((l, i) => {
    if ((zone === STORY) !== (l.place === STORY) || (zone !== STORY && l.area !== zone))
      return;
    const g = by.get(l.kind) ?? { kind: l.kind, done: 0, total: 0, lines: [] };
    by.set(l.kind, g);
    g.total++;
    g.done += states[i].done ? 1 : 0;
    const s = states[i];
    // (what is feasible now is, whatever its chapter, so the area's count and its list agree; what is left stops at the
    // current chapter)
    const shown = show === "all" || (show === "left" ? !s.done && l.chapter <= cur : s.feasible && !s.done);
    if (shown && !rewardsOff.has(l.reward))
      g.lines.push(i);
  });
  const order = (i: number): number => (states[i].done ? 2 : states[i].feasible ? 0 : 1);
  for (const g of by.values())
    g.lines.sort((a, b) => order(a) - order(b) || c.lines[a].chapter - c.lines[b].chapter);
  return [...by.values()].filter((g) => g.lines.length).sort((a, b) => rank(KINDS, a.kind) - rank(KINDS, b.kind));
}

/** The story's next step: its first line not done, what is feasible first (-1 when all is done) */
export function nextStep(c: Catalogue, states: State[]): number {
  let best = -1;
  c.lines.forEach((l, i) => {
    if (l.place !== STORY || states[i].done)
      return;
    if (best < 0 || (states[i].feasible && !states[best].feasible)
      || (states[i].feasible === states[best].feasible && l.chapter < c.lines[best].chapter))
      best = i;
  });
  return best;
}

/** Done and all of one kind, over the whole catalogue (the header's Skulltulas and Pieces of Heart) */
export function kindCount(c: Catalogue, states: State[], kind: string): { done: number; total: number } {
  let done = 0, total = 0;
  c.lines.forEach((l, i) => {
    if (l.kind === kind) {
      total++;
      done += states[i].done ? 1 : 0;
    }
  });
  return { done, total };
}

/** A line's texts in the language shown: 0 French, 1 English (the French when the English is empty) */
export function text(pair: [string, string], lang: 0 | 1): string {
  return lang === 1 && pair[1] ? pair[1] : pair[0];
}

/** Each line's parts by language, worked out once (each row the window draws asks for them, twice) */
const partsCache: [WeakMap<Line, [string, string, string]>, WeakMap<Line, [string, string, string]>] = [new WeakMap(), new WeakMap()];

/** Reward, needs, detail (a note without ║ is all detail) */
export function parts(l: Line, lang: 0 | 1): [string, string, string] {
  const kept = partsCache[lang].get(l);
  if (kept)
    return kept;
  const p = text(l.note, lang).split("║");
  // (each part shows on its own: it starts with a capital, "arc des fées" or not)
  const got: [string, string, string] = p.length >= 3 ? [capital(p[0]), capital(ageless(p[1])), capital(p.slice(2).join("║"))]
    : ["", "", capital(p[0] ?? "")];
  partsCache[lang].set(l, got);
  return got;
}

/** The items only one age uses, by that age's word at the end of a line's needs (French, English) */
const ONE_AGE: [RegExp, RegExp][] = [
  [/^ · (adulte|adult|as an adult)$/, new RegExp("^(arc|arc des fées|fairy bow|grappin|super grappin|grappin long|hookshot|longshot|" +
    "masse des titans|marteau|megaton hammer|bottes de plomb|iron boots|bottes des airs|hover boots|gantelets d'argent|" +
    "silver gauntlets|gantelets d'or|golden gauntlets|tunique goron|goron tunic|tunique zora|zora tunic|bouclier miroir|" +
    "mirror shield|flèches de feu|fire arrows|flèches de lumière|light arrows|épona|epona)$")],
  [/^ · (enfant|child|as a child)$/, /^(boomerang|lance-pierre|lance-pierre des fées|slingshot|fairy slingshot)$/],
];

/** A line's needs without its age when an item it needs is that age's alone ("Fairy Bow · as an adult": "Fairy Bow");
 *  an item that is one way of several (in "or" or in brackets) does not tell the age */
export function ageless(needs: string): string {
  const at = needs.lastIndexOf(" · ");
  if (at < 0)
    return needs;
  const items = needs.slice(0, at), age = needs.slice(at);
  for (const [word, only] of ONE_AGE)
    if (word.test(age) && items.split(", ").some((x) => only.test(x.trim().toLowerCase())))
      return items;
  return needs;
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
/** Needs as they show: each condition with a capital ("Grappin, Bombes · Adulte"), the first and each after ", " or
 *  " · ", its word after an "ou" / "or" that starts it ("Bombes · ou Adulte"); what is in brackets as it is written */
export function conditions(needs: string): string {
  return needs.split(/(\([^)]*\))/).map((p, i) => i % 2 ? p
    : p.replace(i === 0 ? /(^|, | · )((?:ou |or )?)(\p{Ll})/gu : /(, | · )((?:ou |or )?)(\p{Ll})/gu,
      (_, at: string, or: string, c: string) => at + or + c.toUpperCase())).join("");
}
const join = (p: string[]): string => p.filter((x) => x).join(" · ");
/** The first of two ways ("A · ou B", "A or B") */
const firstWay = (s: string): string => s.split(/ · ou | ou | · or | or /)[0];
/** Night, when the detail asks for it (what is there by day is there at night too) */
const moment = (d: string): string => ["la nuit", "de nuit", "at night"].find((n) => d.toLowerCase().includes(n)) ?? "";
/** The first price in the detail */
const cost = (d: string): string => /(\d+ (?:rubis|rupees))/.exec(d)?.[1] ?? "";
/** The detail to its first ':', ';' or '(' */
const firstClause = (d: string): string => d.split(/[:;(]/)[0].trimEnd();

/** What an adult has already, the story's way to the Master Sword (the three stones, the Ocarina of Time and its song):
 *  what a line's needs need not say beside its age */
const ADULT_HAS = new RegExp("^(ocarina|fairy ocarina|ocarina of time|ocarina des fées|ocarina du temps|song of time|" +
  "chant du temps|zelda's lullaby|berceuse de zelda|saria's song|chant de saria|kokiri sword|épée kokiri|deku shield|" +
  "bouclier mojo|goron bracelet|bracelet goron|kokiri emerald|émeraude kokiri|goron's ruby|rubis goron|" +
  "zora's sapphire|saphir zora)$");

/** A line's needs as the value cell says them: the first way, without what is in brackets (the detail below says it
 *  in full) and, when it asks for an adult, without what an adult has already ("Ocarina · as an adult": "As an adult") */
export function brief(needs: string): string {
  const way = firstWay(needs.replace(/\s*\([^)]*\)/g, "")).trim();
  const at = way.lastIndexOf(" · "), age = at < 0 ? "" : way.slice(at);
  if (!/^ · (adulte|adult|as an adult)$/.test(age))
    return conditions(fit(way));
  const items = way.slice(0, at).split(", ").filter((x) => !ADULT_HAS.test(x.trim().toLowerCase()));
  return conditions(fit(items.length ? ageless(items.join(", ") + age) : age.slice(3)));
}

/** What the value cell holds on one line (560 px at 17 px): past it, the first items and how many more */
const BRIEF_MAX = 60;
function fit(needs: string): string {
  if (needs.length <= BRIEF_MAX)
    return needs;
  const at = needs.lastIndexOf(" · "), age = at < 0 ? "" : needs.slice(at);
  const items = (at < 0 ? needs : needs.slice(0, at)).split(", ");
  for (let n = items.length - 1; n > 0; n--) {
    const short = `${items.slice(0, n).join(", ")} +${items.length - n}${age}`;
    if (short.length <= BRIEF_MAX)
      return short;
  }
  return needs;
}

/** The value cell's one thing to know, by what the line is: done; not feasible yet, what it needs (its first way) or
 *  that it comes later in the story; a chest's, a side quest's, a minigame's or the story's reward; for the rest, what
 *  it takes (what to bring, the night, the price), else the start of how to do it */
export function cell(l: Line, s: State, lang: 0 | 1, words: { done: string; later: string }): Cell {
  if (s.done)
    return { tone: "done", text: words.done };
  const [, needs, detail] = parts(l, lang);
  if (!s.feasible)
    return { tone: "missing", text: needs ? brief(needs) : words.later };
  const when = moment(detail), price = cost(detail), r = reward(l, lang);
  if (r && (rank(KINDS, l.kind) <= rank(KINDS, "minigame") || l.kind === "chest"))
    return { tone: "plain", text: capital(join([r, when])) };
  const how = join([needs ? brief(needs) : "", when, price]);
  return { tone: "plain", text: capital(how || firstClause(detail)) };
}
