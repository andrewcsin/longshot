// Gossip stone hints, by OoTR's hint distributions (data/Hints/*.json: how many hints of each type, how many stones
// each) and in OoTR's own words (hintTable: a location's and an item's vague and clear texts, the areas' names).
// Every hint is kept as data too (its type, location, item, area), so a test can check it is true.

import { HINT_TABLE } from "../data/ootr-hints.js";
import { HINT_AREAS } from "../data/ootr-hint-areas.js";
import { HINT_DISTS } from "../data/ootr-hint-dists.js";
import type { Location, World } from "./world.js";
import type { Rng } from "./rng.js";
import { isMajor } from "./generate.js";

export interface Hint {
  /** the gossip stones (OoTR's names) that tell it */
  stones: string[];
  type: string;
  text: string;
  location?: string;
  item?: string;
  area?: string;
  count?: number;
}

const TEXT = new Map(HINT_TABLE.map((h) => [h[0], h]));
const AREA = new Map(HINT_AREAS.map((a) => [a[0], a]));

/** an area as the hints say it ("#Kokiri Forest#"), with its preposition when asked */
export function areaText(area: string, withPreposition = false): string {
  const a = AREA.get(area);
  if (!a) return area;
  const name = `#${a[3]}#`;
  return withPreposition && a[2] ? `${a[2]} ${name}` : name;
}

function pick(rng: Rng, t: string[] | string): string {
  return Array.isArray(t) ? t[rng.below(t.length)] : t;
}

function itemText(item: string, rng: Rng, clear: boolean): string {
  const e = TEXT.get(item);
  if (!e) return item;
  return clear && e[2] ? e[2] : pick(rng, e[1]);
}

/** strip OoTR's text codes (sound effects ${...}, & for a new line) for plain text */
export function plain(text: string): string {
  return text.replace(/\$\{[^}]*\}/g, "").replace(/&/g, " ").replace(/\^/g, " ").replace(/\s+/g, " ").trim();
}

export function makeHints(w: World, rng: Rng, required: Set<Location>, barren: string[], distName: string, clear: boolean): Hint[] {
  const dist = HINT_DISTS[distName] ?? HINT_DISTS["balanced"];
  const stones = w.stones.map((s) => s.name);
  const free = rng.shuffle(stones.slice());
  const out: Hint[] = [];
  const hinted = new Set<string>();
  const shuffledLoc = (l: Location) => l.kind === "shuffled" && l.item !== null;

  const removed = new Set((dist.remove_locations ?? []).map((r) => r.location));
  const added = (dist.add_locations ?? []).filter((r) => r.types.includes("always")).map((r) => r.location);
  const alwaysNames = HINT_TABLE.filter((h) => h[3].includes("always")).map((h) => h[0]).concat(added).filter((n) => !removed.has(n));
  const sometimesNames = HINT_TABLE.filter((h) => h[3].includes("sometimes")).map((h) => h[0]).filter((n) => !removed.has(n));

  const say = (type: string, make: () => Omit<Hint, "stones" | "type"> | null, copies: number): boolean => {
    if (free.length < copies) return false;
    const h = make();
    if (!h) return false;
    out.push({ ...h, type, stones: free.splice(0, Math.max(1, copies)) });
    return true;
  };
  const locationHint = (l: Location): Omit<Hint, "stones" | "type"> => {
    const e = TEXT.get(l.name);
    const where = e ? (clear && e[2] ? e[2] : pick(rng, e[1])) : `#${l.name}#`;
    hinted.add(l.name);
    return { text: `They say that ${where} #${itemText(l.item!, rng, clear)}#.`, location: l.name, item: l.item! };
  };
  const wothAreas = () => {
    const areas = new Set<string>();
    for (const l of required) if (shuffledLoc(l) && l.region.area !== "ROOT") areas.add(l.region.area);
    return [...areas];
  };
  const kinds: Record<string, (copies: number) => boolean> = {
    always: (c) => {
      let any = false;
      for (const n of alwaysNames) {
        const l = w.location.get(n);
        if (l && shuffledLoc(l) && !hinted.has(n)) any = say("always", () => locationHint(l), c) || any;
      }
      return any;
    },
    woth: (c) => say("woth", () => {
      const areas = wothAreas().filter((a) => !out.some((h) => h.type === "woth" && h.area === a));
      if (!areas.length) return null;
      const a = rng.pick(areas);
      return { text: `They say that ${areaText(a)} is on the way of the hero.`, area: a };
    }, c),
    goal: (c) => say("goal", () => {
      const ls = [...required].filter((l) => shuffledLoc(l) && !hinted.has(l.name) && l.region.area !== "ROOT");
      if (!ls.length) return null;
      const l = rng.pick(ls);
      hinted.add(l.name);
      return { text: `They say that ${areaText(l.region.area)} is on the path of the hero.`, area: l.region.area, location: l.name, item: l.item! };
    }, c),
    barren: (c) => say("barren", () => {
      const left = barren.filter((a) => !out.some((h) => h.type === "barren" && h.area === a));
      if (!left.length) return null;
      const a = rng.pick(left);
      return { text: `They say that plundering ${areaText(a)} is a foolish choice.`, area: a };
    }, c),
    sometimes: (c) => say("sometimes", () => {
      const ls = sometimesNames.map((n) => w.location.get(n)).filter((l): l is Location => !!l && shuffledLoc(l) && !hinted.has(l.name));
      return ls.length ? locationHint(rng.pick(ls)) : null;
    }, c),
    dual: (c) => kinds.sometimes(c),
    song: (c) => say("song", () => {
      const ls = w.locations.filter((l) => l.type === "Song" && shuffledLoc(l) && !hinted.has(l.name));
      return ls.length ? locationHint(rng.pick(ls)) : null;
    }, c),
    overworld: (c) => say("overworld", () => {
      const ls = w.locations.filter((l) => shuffledLoc(l) && !l.region.dungeon && !hinted.has(l.name) && TEXT.has(l.name));
      return ls.length ? locationHint(rng.pick(ls)) : null;
    }, c),
    dungeon: (c) => say("dungeon", () => {
      const ls = w.locations.filter((l) => shuffledLoc(l) && !!l.region.dungeon && !hinted.has(l.name) && TEXT.has(l.name));
      return ls.length ? locationHint(rng.pick(ls)) : null;
    }, c),
    item: (c) => say("item", () => {
      const ls = w.locations.filter((l) => shuffledLoc(l) && isMajor(l.item!) && !hinted.has(l.name) && l.region.area !== "ROOT");
      if (!ls.length) return null;
      const l = rng.pick(ls);
      hinted.add(l.name);
      return { text: `They say that #${itemText(l.item!, rng, clear)}# can be found ${areaText(l.region.area, true)}.`, location: l.name, item: l.item!, area: l.region.area };
    }, c),
    important_check: (c) => say("important_check", () => {
      const areas = [...new Set(w.locations.filter(shuffledLoc).map((l) => l.region.area))].filter((a) => a !== "ROOT"
        && !out.some((h) => h.type === "important_check" && h.area === a));
      if (!areas.length) return null;
      const a = rng.pick(areas);
      const n = w.locations.filter((l) => shuffledLoc(l) && l.region.area === a && isMajor(l.item!)).length;
      return { text: `They say that ${areaText(a)} has ${n} important check${n === 1 ? "" : "s"}.`, area: a, count: n };
    }, c),
    random: (c) => say("random", () => {
      const ls = w.locations.filter((l) => shuffledLoc(l) && !hinted.has(l.name));
      return ls.length ? locationHint(rng.pick(ls)) : null;
    }, c),
    junk: (c) => say("junk", () => {
      const j = HINT_TABLE.filter((h) => h[3].includes("junk"));
      return { text: plain(pick(rng, j[rng.below(j.length)][1])) };
    }, c),
  };

  // fixed counts first, in the distribution's order; then weighted draws until every stone has a hint
  const types = Object.entries(dist.distribution).filter(([t]) => kinds[t]).sort((a, b) => a[1].order - b[1].order);
  for (const [t, d] of types) {
    if (t === "always") { if (d.copies > 0) kinds.always(d.copies); continue; }
    for (let i = 0; i < d.fixed; i++) if (!kinds[t](Math.max(1, d.copies))) break;
  }
  const weighted = types.filter(([, d]) => d.weight > 0);
  let guard = 0;
  while (free.length && weighted.length && guard++ < 400) {
    const [t, d] = weighted[rng.weighted(weighted.map(([, x]) => x.weight))];
    if (!kinds[t](Math.max(1, d.copies))) kinds.junk(1);
  }
  while (free.length) kinds.junk(1);
  return out;
}
