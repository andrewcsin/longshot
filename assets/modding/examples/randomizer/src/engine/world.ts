// The world of one seed: OoTR's regions with their rules compiled for the seed's settings, its locations and events,
// and what each location is to this seed (shuffled, fixed to its vanilla item, or not in the game).

import { REGIONS } from "../data/ootr-world.js";
import { HELPERS } from "../data/ootr-helpers.js";
import { LOCATIONS } from "../data/ootr-locations.js";
import { ITEMS } from "../data/ootr-items.js";
import { HINT_AREAS } from "../data/ootr-hint-areas.js";
import type { ItemDef } from "../data/types.js";
import { Compiler, REFERENCED, esc, hasRule, allOf, type Rule, type RuleNode, type RuleState, type Fn, type Age } from "./rules.js";
import { TRICK_NAMES, type Settings } from "./settings.js";

export const ITEM_INFO = new Map<string, ItemDef>(ITEMS.map((i) => [i[0], i]));
const SOLVER_ITEMS = new Map<string, string>();
for (const [name, , , special] of ITEMS) if (!special || special.junk === undefined) SOLVER_ITEMS.set(esc(name), name);

export interface Region {
  name: string;
  idx: number;
  area: string;          // OoTR hint area id (KOKIRI_FOREST...)
  dungeon: string | null;
  exits: { to: number; rule: Rule }[];
  locations: Location[];
  events: { id: string; rule: Rule }[];
  timePasses: boolean;
}

export type Kind =
  | "shuffled"    // the fill places an item here
  | "fixed"       // the game gives its own item, and the logic knows it
  | "unbound"     // a drop the game's placements did not name: the game gives its own item, as "fixed"
  | "event";      // an OoTR event location (Ganon, Pierre...)

export interface Location {
  name: string;
  type: string;
  vanilla: string | null;
  categories: string[];
  region: Region;
  rule: Rule;
  /** its rule before a seed's price was added */
  baseRule: Rule;
  kind: Kind;
  item: string | null;
  /** an excluded location: junk only */
  excluded: boolean;
  /** locations bound together in the game (one of n same drops in a map): each needs all of their rules */
  group: Location[] | null;
  /** a shop's price (rupees) */
  price: number | null;
}

/** a gossip stone (OoTR's HintStone locations): where it is, and what reading it needs */
export interface Stone {
  name: string;
  region: Region;
  rule: Rule;
}

export interface World {
  stones: Stone[];
  /** every item (or event) the world's rules ask for, with the largest count asked: what the fill counts as progression */
  referenced: Map<string, number>;
  settings: Settings;
  regions: Region[];
  byName: Map<string, Region>;
  locations: Location[];
  location: Map<string, Location>;
  root: Region;
  unknownNames: string[];
  /** constants the rules read */
  consts: Map<string, unknown>;
}

/** The OoTR location types whose item is a placement's drop in the game (rules.rewards) */
export const DROP_TYPES = new Set(["Chest", "Freestanding", "Collectable", "BossHeart", "GS Token"]);

export function areaDungeon(area: string): string | null {
  const a = HINT_AREAS.find((h) => h[0] === area);
  return a ? a[6] : null;
}

const DUNGEON_AREA = new Map<string, string>(HINT_AREAS.filter((h) => h[6]).map((h) => [h[6]!, h[0]]));

export function buildWorld(settings: Settings, tricks: Set<string>, extraConsts: Record<string, unknown>): World {
  REFERENCED.clear();   // (filled as this world's rules compile; copied into the world at the end)
  const consts = new Map<string, unknown>();
  for (const [k, v] of Object.entries(settings)) consts.set(k, v);
  for (const t of TRICK_NAMES) consts.set(t, tricks.has(t));
  for (const [k, v] of Object.entries(extraConsts)) consts.set(k, v);

  const helpers = new Map<string, [string[], string]>();
  for (const [sig, body] of HELPERS) {
    const m = /^(\w+)(?:\((.*)\))?$/.exec(sig)!;
    helpers.set(m[1], [m[2] ? m[2].split(",").map((x) => x.trim()) : [], body]);
  }

  const regions: Region[] = [];
  const byName = new Map<string, Region>();
  for (const d of REGIONS) {
    const r: Region = { name: d.name, idx: regions.length, area: d.hint ?? "", dungeon: d.dungeon ?? null, exits: [],
      locations: [], events: [], timePasses: !!d.time_passes };
    regions.push(r);
    byName.set(d.name, r);
  }

  const unknown = new Set<string>();
  const pending: { region: string; node: RuleNode; id: string }[] = [];
  const subrules = new Map<string, string>();
  let subrulesMade = new Map<string, number>();
  const tod = settings.logic_no_night_tokens_without_suns_song;
  const compiler = new Compiler({
    helpers, items: SOLVER_ITEMS, consts,
    subrule(region, key, node) {
      const k = region + "\u0000" + key;
      let id = subrules.get(k);
      if (!id) {
        const n = (subrulesMade.get(region) ?? 0) + 1;
        subrulesMade.set(region, n);
        id = esc(`${region} Subrule ${n}`);
        subrules.set(k, id);
        pending.push({ region, node, id });
      }
      return id;
    },
    stateCall: (name, args) => stateCall(name, args, settings),
    unknown: (name) => unknown.add(name),
    nightTokenRule: () => !!tod,
  });

  const locDefs = new Map(LOCATIONS.map((l) => [l[0], l]));
  const locations: Location[] = [];
  const location = new Map<string, Location>();
  const stones: Stone[] = [];
  for (const d of REGIONS) {
    const r = byName.get(d.name)!;
    for (const [name, src] of d.locations ?? []) {
      const def = locDefs.get(name);
      if (!def) throw new Error(`location ${name} has no table entry`);
      const [, type, vanilla, cats] = def;
      if (type === "Hint") continue;
      if (type === "HintStone") { stones.push({ name, region: r, rule: compiler.compile(src, { region: d.name, type }) }); continue; }
      const rule = compiler.compile(src, { region: d.name, type });
      const loc: Location = { name, type, vanilla, categories: cats, region: r, rule, baseRule: rule,
        kind: "fixed", item: null, excluded: false, group: null, price: null };
      r.locations.push(loc);
      locations.push(loc);
      location.set(name, loc);
    }
    for (const [name, src] of d.events ?? []) r.events.push({ id: esc(name), rule: compiler.compile(src, { region: d.name, type: "Event" }) });
    for (const [to, src] of d.exits ?? []) {
      const t = byName.get(to);
      if (!t) throw new Error(`exit to unknown region ${to}`);
      r.exits.push({ to: t.idx, rule: compiler.compile(src, { region: d.name, type: "Exit" }) });
    }
    if (d.savewarp) {
      const t = byName.get(d.savewarp);
      if (t) r.exits.push({ to: t.idx, rule: true });
    }
  }
  // subrules (here/at), which may make more
  for (let i = 0; i < pending.length; i++) {
    const p = pending[i];
    const r = byName.get(p.region);
    if (!r) throw new Error(`at() names an unknown region ${p.region}`);
    r.events.push({ id: p.id, rule: compiler.compileNode(p.node, { region: p.region, type: "Event" }) });
  }

  // hint areas: a region without one takes the nearest one leading to it (OoTR's HintArea.at), dungeons their own
  for (const r of regions) if (!r.area && r.dungeon) r.area = DUNGEON_AREA.get(r.dungeon) ?? "";
  const into = new Map<number, number[]>();
  for (const r of regions) for (const e of r.exits) {
    if (!into.has(e.to)) into.set(e.to, []);
    into.get(e.to)!.push(r.idx);
  }
  for (const r of regions) {
    if (r.area) continue;
    const seen = new Set([r.idx]);
    let queue = [r.idx];
    let found = "";
    while (queue.length && !found) {
      const next: number[] = [];
      for (const i of queue) for (const j of into.get(i) ?? []) {
        if (seen.has(j)) continue;
        seen.add(j);
        if (regions[j].area && regions[j].area !== "ROOT") { found = regions[j].area; break; }
        next.push(j);
      }
      queue = next;
    }
    r.area = found || "ROOT";
  }
  for (const r of regions) if (!r.dungeon) r.dungeon = areaDungeon(r.area);

  // shops' rules (OoTR's Rules.set_shop_rules): wallets, age, bottles, bombchus
  const wallet1 = hasRule("Progressive_Wallet", 1), wallet2 = hasRule("Progressive_Wallet", 2);
  const isAdult: Fn = (_s, g) => g === "adult";
  const bottle = stateCall("has_bottle", [], settings) as Rule;
  const chus = compiler.compile("found_bombchus", { region: "Root", type: "Shop" });
  for (const loc of locations) {
    if (loc.type !== "Shop" || !loc.vanilla) continue;
    const it = loc.vanilla;
    const add: Rule[] = [loc.rule];
    if (["Buy Fish", "Buy Goron Tunic", "Buy Bombchu (20)", "Buy Bombs (30)"].includes(it)) add.push(wallet1);
    if (["Buy Zora Tunic", "Buy Blue Fire"].includes(it)) add.push(wallet2);
    if (["Buy Goron Tunic", "Buy Zora Tunic"].includes(it)) add.push(isAdult);
    if (["Buy Blue Fire", "Buy Blue Potion", "Buy Bottle Bug", "Buy Fish", "Buy Green Potion", "Buy Poe",
      "Buy Red Potion for 30 Rupees", "Buy Red Potion for 40 Rupees", "Buy Red Potion for 50 Rupees", "Buy Fairy's Spirit"].includes(it))
      add.push(bottle);
    if (["Buy Bombchu (10)", "Buy Bombchu (20)", "Buy Bombchu (5)"].includes(it)) add.push(chus);
    loc.rule = loc.baseRule = allOf(add);
  }

  return { settings, regions, byName, locations, location, stones, referenced: new Map(REFERENCED), root: byName.get("Root")!, unknownNames: [...unknown].sort(), consts };
}

/** OoTR's State functions (State.py), as rules */
function stateCall(name: string, args: unknown[], s: Settings): Rule | null {
  const count = (st: RuleState, id: string) => st.count[id] ?? 0;
  const refer = (ids: string[], n = 1) => { for (const id of ids) if ((REFERENCED.get(id) ?? 0) < n) REFERENCED.set(id, n); };
  switch (name) {
    case "has_bottle": {
      const bottles = [...ITEM_INFO.values()].filter((i) => i[3]?.bottle).map((i) => esc(i[0]));
      refer(bottles);
      return (st) => bottles.some((b) => count(st, b) > 0) || count(st, "Rutos_Letter") >= 2;
    }
    case "had_night_start": return ["sunset", "evening", "midnight", "witching-hour"].includes(String(s.starting_tod));
    case "has_stones": case "has_medallions": case "has_dungeon_rewards": {
      const n = Number(args[0]);
      const ids = [...ITEM_INFO.values()].filter((i) => name === "has_stones" ? i[3]?.stone : name === "has_medallions" ? i[3]?.medallion
        : i[3]?.stone || i[3]?.medallion).map((i) => esc(i[0]));
      if (n > 0) refer(ids);
      return n <= 0 ? true : (st) => { let c = 0; for (const i of ids) if (count(st, i) > 0) c++; return c >= n; };
    }
    case "has_hearts": {
      const n = Number(args[0]);
      refer(["Piece_of_Heart"], 4 * Math.max(0, n - 3));
      return (st) => Math.floor(count(st, "Piece_of_Heart") / 4) + 3 >= n;
    }
    case "has_ocarina_buttons": {
      const n = Number(args[0]);
      const ids = [...ITEM_INFO.values()].filter((i) => i[3]?.ocarina_button).map((i) => esc(i[0]));
      refer(ids);
      return (st) => ids.filter((i) => count(st, i) > 0).length >= n;
    }
    case "can_live_dmg": {
      const hearts = Number(args[0]);
      const revive = args[1] === undefined ? true : !!args[1], nayrus = args[2] === undefined ? true : !!args[2];
      const mult = String(s.damage_multiplier);
      const limit = mult === "ohko" ? 0 : mult === "quadruple" ? 0.75 : mult === "double" ? 1.5 : mult === "normal" ? 3 : mult === "half" ? 6 : 0;
      if (hearts < limit) return true;
      return (st) => (revive && (count(st, "Fairy") > 0 || count(st, "Buy_Fairys_Spirit") > 0))
        || (nayrus && count(st, "Nayrus_Love") > 0 && count(st, "Magic_Meter") > 0);
    }
    case "has_soul": return true;
    case "has_all_notes_for_song": return true;   // (individual ocarina notes are not shuffled)
    case "region_has_shortcuts": return false;    // (no dungeon shortcuts)
    case "guarantee_hint": return true;
  }
  return null;
}

/** an escaped id for an item or event name */
export { esc };
export type { Age };
