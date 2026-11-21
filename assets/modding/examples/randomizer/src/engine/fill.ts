// The item pool and the fill: which locations this seed shuffles, the items that go there, and OoTR's assumed fill
// (Fill.py's distribute_items_restrictive: dungeon items first, inside what their setting allows; then songs where
// songs stay on song locations; then every progression item, each placed where it is reachable with every item not
// yet placed assumed held; then the rest at random, junk only on excluded locations).

import type { Location, World } from "./world.js";
import { DROP_TYPES, ITEM_INFO, esc } from "./world.js";
import { allOf, hasRule } from "./rules.js";
import { addItem, Search } from "./search.js";
import type { Rng } from "./rng.js";
import type { Capabilities, Settings } from "./settings.js";

export const DUNGEONS = ["Deku Tree", "Dodongos Cavern", "Jabu Jabus Belly", "Forest Temple", "Fire Temple", "Water Temple",
  "Shadow Temple", "Spirit Temple", "Bottom of the Well", "Ice Cavern", "Gerudo Training Ground", "Ganons Castle"];

const JUNK = ["Rupees (5)", "Rupees (20)", "Deku Nuts (5)", "Bombs (5)", "Arrows (10)", "Recovery Heart", "Deku Stick (1)", "Rupees (50)"];

/** the dungeon an item belongs to ("Small Key (Forest Temple)": "Forest Temple"), or null */
export function itemDungeon(item: string): string | null {
  const m = /\(([^)]+)\)$/.exec(item);
  return m && DUNGEONS.includes(m[1]) ? m[1] : null;
}

export function itemType(item: string): string {
  return ITEM_INFO.get(item)?.[1] ?? "Item";
}

const DUNGEON_ITEM_SETTING: Record<string, string> = {
  SmallKey: "shuffle_smallkeys", BossKey: "shuffle_bosskeys", Map: "shuffle_map", Compass: "shuffle_compass",
  GanonBossKey: "shuffle_ganon_bosskey",
};

/** true when the item is placed by the assumed fill: the logic asks for it (up to the count it asks for) */
export class Progression {
  private left = new Map<string, number>();
  constructor(referenced: Map<string, number>, start: Map<string, number>) {
    for (const [id, n] of referenced) this.left.set(id, n);
    for (const [item, n] of start) {
      const id = esc(item);
      if (this.left.has(id)) this.left.set(id, Math.max(0, this.left.get(id)! - n));
    }
  }
  /** whether this copy of item counts as progression (and takes one of its count) */
  take(item: string): boolean {
    const info = ITEM_INFO.get(item);
    if (!info || info[2] !== true) return false;
    const id = esc(item);
    let n = this.left.get(id) ?? 0;
    const alias = info[3]?.alias as [string, number] | undefined;
    if (n <= 0 && alias) {
      const a = esc(alias[0]);
      const m = this.left.get(a) ?? 0;
      if (m > 0) { this.left.set(a, Math.max(0, m - alias[1])); return true; }
    }
    if (n <= 0) return false;
    this.left.set(id, n - 1);
    return true;
  }
}

export interface Pool {
  progression: string[];
  dungeonItems: { item: string; where: string }[];
  songs: string[];
  rest: string[];
}

/** a shop slot's price, and the wallet its rule then needs (OoTR's create_shop_rule) */
export function setPrice(loc: Location, price: number): void {
  loc.price = price;
  const wallets = price > 500 ? 3 : price > 200 ? 2 : price > 99 ? 1 : 0;
  loc.rule = wallets ? allOf([loc.baseRule, hasRule("Progressive_Wallet", wallets)]) : loc.baseRule;
}

/** The shops' slots this seed shuffles: shopsanity's count in each shop, taken from the slots whose Buy item the
 *  logic does not ask for, so that a shop keeps what the logic needs from it (OoTR keeps its min_shop_items) */
let shopSlots = new Set<string>();
function chooseShopSlots(w: World, s: Settings): Set<string> {
  const n = s.shopsanity === "off" ? 0 : s.shopsanity === "random" ? 4 : Number(s.shopsanity);
  const shops = new Map<string, Location[]>();
  for (const l of w.locations) if (l.type === "Shop") {
    const k = l.name.replace(/ Item \d$/, "");
    if (!shops.has(k)) shops.set(k, []);
    shops.get(k)!.push(l);
  }
  const out = new Set<string>();
  for (const slots of shops.values()) {
    const free = slots.filter((l) => !w.referenced.has(esc(l.vanilla ?? ""))).concat(slots.filter((l) => w.referenced.has(esc(l.vanilla ?? ""))));
    for (const l of free.slice(0, n)) out.add(l.name);
  }
  return out;
}

function shuffles(loc: Location, s: Settings, caps: Capabilities): boolean {
  const t = loc.type, cats = loc.categories, name = loc.name;
  if (DROP_TYPES.has(t)) {
    if (!caps.drops) return false;
    if (t === "GS Token") {
      if (!caps.tokens) return false;
      const ts = String(s.tokensanity), dungeon = !!loc.region.dungeon;
      return ts === "all" || (ts === "dungeons" && dungeon) || (ts === "overworld" && !dungeon);
    }
    if (t === "Freestanding") {
      const fs = String(s.shuffle_freestanding_items), dungeon = !!loc.region.dungeon;
      return fs === "all" || (fs === "dungeons" && dungeon) || (fs === "overworld" && !dungeon);
    }
    if (name === "KF Kokiri Sword Chest") return !!s.shuffle_kokiri_sword;
    if (name.startsWith("GF ") && cats.includes("Thieves' Hideout")) return false;
    return true;
  }
  if (t === "Song") return caps.songs && s.shuffle_song_items !== "vanilla";
  if (t === "Boss") return caps.bosses && s.shuffle_dungeon_rewards === "reward";
  if (t === "Shop") return caps.shops && shopSlots.has(name);
  if (t === "Scrub" || t === "GrottoScrub") return caps.scrubs && s.shuffle_scrubs !== "off";
  if (t === "NPC" || t === "Cutscene") {
    if (!caps.npcs) return false;
    if (cats.includes("Cows")) return caps.cows && !!s.shuffle_cows;
    if (name === "LW Gift from Saria" || name === "HF Ocarina of Time Item") return !!s.shuffle_ocarinas;
    if (name === "HC Malon Egg") return (s.shuffle_child_trade as string[]).includes("Weird Egg");
    if (name === "HC Zeldas Letter") return (s.shuffle_child_trade as string[]).includes("Zeldas Letter");
    if (name === "Hideout Gerudo Membership Card") return !!s.shuffle_gerudo_card;
    if (name === "ZR Magic Bean Salesman") return !!s.shuffle_beans;
    if (["Wasteland Bombchu Salesman", "GC Medigoron", "Kak Granny Buy Blue Potion"].includes(name)) return !!s.shuffle_expensive_merchants;
    if (name.startsWith("ZR Frogs") && name !== "ZR Frogs Ocarina Game" && name !== "ZR Frogs in the Rain") return !!s.shuffle_frog_song_rupees;
    if (name === "Kak 100 Gold Skulltula Reward") return !!s.shuffle_100_skulltula_rupee;
    if (name.includes("Loach")) return s.shuffle_loach_reward !== "off";
    if (ITEM_INFO.get(loc.vanilla ?? "")?.[3]?.trade && loc.vanilla && !["Pocket Egg", "Weird Egg", "Chicken", "Zeldas Letter"].includes(loc.vanilla))
      return !!s.adult_trade_shuffle;
    if (name === "Gift from Sages" || name === "ToT Light Arrows Cutscene") return false;
    return true;
  }
  return false;
}

/** Decide each location's kind and the pool. Returns the pool, and the starting items that the pool lost. */
export function makePool(w: World, caps: Capabilities, start: Map<string, number>, excluded: Set<string>,
                         available: Set<string> | null, rng: Rng, warn: (s: string) => void): Pool {
  const s = w.settings;
  const progression = new Progression(w.referenced, start);
  const items: string[] = [];
  const dungeonItems: { item: string; where: string }[] = [];
  const startLeft = new Map(start);
  const song = s.shuffle_song_items === "song";
  shopSlots = chooseShopSlots(w, s);
  // (a dungeon with a drop the game's placements did not name, its key's or another's: its small keys stay the game's.
  //  Its keys would go only in the places that were bound, often all behind its own locked doors, so the fill finds no
  //  room (the game run's Spirit Temple: 3 of its 13 recovery hearts bound); and keys bound by count alone may not be the
  //  chests OoTR means. generate.ts's vanillaKeyDungeons then gives the logic all of the dungeon's keys)
  const partKeys = new Set<string>();
  if (available)
    for (const loc of w.locations)
      if (DROP_TYPES.has(loc.type) && !available.has(loc.name)) {
        if (loc.vanilla && /^Small Key \(/.test(loc.vanilla)) partKeys.add(loc.vanilla);
        if (loc.region.dungeon) partKeys.add(`Small Key (${loc.region.dungeon})`);
      }

  for (const loc of w.locations) {
    loc.item = null; loc.group = null; loc.price = null; loc.rule = loc.baseRule;
    loc.excluded = excluded.has(loc.name);
    if (loc.type === "Event" || loc.vanilla === null || ["Triforce", "Time Travel", "Scarecrow Song", "Deliver Letter"].includes(loc.vanilla)) {
      loc.kind = "event"; loc.item = loc.vanilla; continue;
    }
    if (!shuffles(loc, s, caps)) { loc.kind = "fixed"; loc.item = loc.vanilla; continue; }
    loc.kind = "shuffled";
    const v = loc.vanilla;
    if (loc.type === "Shop") {
      // a shop's slot of its own: a random price (OoTR's shopsanity), and the wallet it needs. Its Buy item leaves
      // the pool (a Buy item is a shop's only: it is never placed elsewhere)
      setPrice(loc, 5 * rng.below(61));
      items.push(junk(rng));
      continue;
    }
    if (itemType(v) === "Shop") { items.push(junk(rng)); continue; }   // (a scrub's sale: the pool gets junk, as a Buy item is a shop's)
    const setting = DUNGEON_ITEM_SETTING[itemType(v)];
    const unbound = !!available && DROP_TYPES.has(loc.type) && !available.has(loc.name);
    if (setting && String(s[setting]) === "vanilla") { loc.kind = "fixed"; loc.item = v; continue; }
    if (!caps.worldFlags && v === "Small Key (Fire Temple)") { loc.kind = "fixed"; loc.item = v; continue; }   // (generate.ts says why)
    if (partKeys.has(v) && !unbound) { loc.kind = "fixed"; loc.item = v; continue; }   // (above: the game's own keys)
    // (a drop the game's placements did not name: the game gives its own item there, and the logic counts it there)
    if (unbound) { loc.kind = "unbound"; loc.item = v; continue; }
    if (setting) {
      const mode = String(s[setting]);
      if (mode === "remove" || mode === "startwith") { startLeft.set(v, (startLeft.get(v) ?? 0) + 1); items.push(junk(rng)); continue; }
      if (itemType(v) === "GanonBossKey" && !["dungeon", "keysanity", "any_dungeon", "overworld"].includes(mode)) {
        items.push(junk(rng));   // (given by a condition: placed at its own location below)
        continue;
      }
      dungeonItems.push({ item: v, where: mode });
      continue;
    }
    items.push(v);
  }

  // Ganon's boss key given by a condition (OoTR: Gift from Sages, or the Light Arrows cutscene on_lacs)
  const gbk = String(s.shuffle_ganon_bosskey), bk = "Boss Key (Ganons Castle)";
  const sages = w.location.get("Gift from Sages"), lacs = w.location.get("ToT Light Arrows Cutscene");
  if (["stones", "medallions", "dungeons", "tokens", "hearts"].includes(gbk) && sages) { sages.kind = "fixed"; sages.item = bk; }
  if (gbk === "on_lacs" && lacs) {
    if (lacs.kind === "shuffled") items.splice(items.indexOf(lacs.vanilla!), 1, junk(rng));
    else if (lacs.vanilla) {   // (the Light Arrows go to the pool, in a junk item's place)
      const j = items.findIndex((x) => JUNK.includes(x));
      if (j >= 0) items[j] = lacs.vanilla; else warn("no room in the pool for the Light Arrows");
    }
    lacs.kind = "fixed"; lacs.item = bk;
  }
  if (gbk === "remove") startLeft.set(bk, 1);

  // the starting items replace their copies in the pool with junk (OoTR)
  for (const [item, n] of start) {
    let left = n;
    for (let i = 0; i < items.length && left > 0; i++) if (items[i] === item) { items[i] = junk(rng); left--; }
  }
  for (const [k, v] of startLeft) start.set(k, v);

  // the item pool's size (OoTR's item_pool_value), on the shuffled items' own
  const value = String(s.item_pool_value);
  if (value === "plentiful" || value === "ludicrous") {
    const extra = ["Progressive Hookshot", "Progressive Strength Upgrade", "Progressive Scale", "Bomb Bag", "Bow", "Slingshot",
      "Megaton Hammer", "Iron Boots", "Hover Boots", "Lens of Truth", "Magic Meter", "Dins Fire", "Fire Arrows", "Boomerang",
      "Bottle", "Ocarina", "Zora Tunic", "Goron Tunic", "Mirror Shield", "Progressive Wallet", "Light Arrows"];
    for (const e of extra) { const j = items.findIndex((x) => JUNK.includes(x)); if (j < 0) break; items[j] = e; }
  } else if (value === "scarce" || value === "minimal") {
    let hc = value === "minimal" ? 99 : 4;
    for (let i = 0; i < items.length; i++) {
      if (items[i] === "Heart Container" && hc-- > 0) items[i] = junk(rng);
      if (value === "minimal" && items[i] === "Piece of Heart") items[i] = junk(rng);
    }
  }

  const prog: string[] = [], songs: string[] = [], rest: string[] = [];
  for (const it of items) {
    if (song && itemType(it) === "Song") songs.push(it);
    else if (progression.take(it)) prog.push(it);
    else rest.push(it);
  }
  for (const d of dungeonItems) progression.take(d.item);
  void warn;
  return { progression: prog, dungeonItems, songs, rest };
}

function junk(rng: Rng): string {
  return JUNK[rng.below(JUNK.length)];
}

/** whether the item may go to the location (OoTR's item rules, and the dungeon items' settings) */
export function allowed(loc: Location, item: string, where: string | null, s: Settings): boolean {
  if (loc.kind !== "shuffled" || loc.item !== null) return false;
  const t = itemType(item);
  if (t === "Shop" || t === "Event") return false;
  if (loc.type === "Shop" && (t === "Shop")) return false;
  if (s.shuffle_song_items === "song") {
    if (t === "Song" && loc.type !== "Song") return false;
    // (OoTR: a song location takes other items only when a song is started with, so its song has no place)
    if (t !== "Song" && loc.type === "Song" && !startsWithSong(s)) return false;
  }
  if (loc.type === "Boss" && s.shuffle_dungeon_rewards === "reward" && t !== "DungeonReward") return false;
  if (loc.type !== "Boss" && t === "DungeonReward" && s.shuffle_dungeon_rewards === "reward") return false;
  if (loc.excluded && (ITEM_INFO.get(item)?.[2] !== null || t !== "Item")) return false;
  if (where) {
    const d = loc.region.dungeon;
    if (where === "dungeon") return d === itemDungeon(item) || (t === "GanonBossKey" && d === "Ganons Castle");
    if (where === "any_dungeon") return !!d;
    if (where === "overworld") return !d;
  }
  return true;
}

const SONGS = new Set(["lullaby", "eponas_song", "sarias_song", "suns_song", "song_of_time", "song_of_storms", "minuet", "bolero",
  "serenade", "requiem", "nocturne", "prelude"]);
function startsWithSong(s: Settings): boolean {
  return ((s.starting_songs as string[]) ?? []).some((k) => SONGS.has(k));
}

export class FillError extends Error {}

/** Place items with the assumed fill: each where it is reachable with every item not yet placed (and `assumed`) held */
export function fillRestrictive(w: World, rng: Rng, start: Map<string, number>, items: { item: string; where: string | null }[],
                                assumed: string[], locs: Location[]): void {
  const order = rng.shuffle(items.slice());
  // place the most restricted (dungeon) items first, as OoTR sorts by its own priority
  order.sort((a, b) => (a.where ? 0 : 1) - (b.where ? 0 : 1));
  const remaining = order.slice();
  while (remaining.length) {
    const next = remaining.shift()!;
    const base: Record<string, number> = {};
    for (const [k, v] of start) addItem(base, k, v);
    for (const r of remaining) addItem(base, r.item);
    for (const a of assumed) addItem(base, a);
    const search = new Search(w, base);
    const candidates = locs.filter((l) => l.item === null && allowed(l, next.item, next.where, w.settings) && search.got.has(l));
    if (!candidates.length) {
      const free = locs.filter((l) => l.item === null && allowed(l, next.item, next.where, w.settings));
      throw new FillError(`no place for ${next.item} (${free.length} free, none reachable: ${free.slice(0, 4).map((l) => l.name).join(", ")})`);
    }
    const loc = candidates[rng.below(candidates.length)];
    loc.item = next.item;
  }
}

/** The rest: anywhere they may go */
export function fastFill(w: World, rng: Rng, items: { item: string; where: string | null }[], locs: Location[]): void {
  for (const it of rng.shuffle(items.slice())) {
    const c = locs.filter((l) => l.item === null && allowed(l, it.item, it.where, w.settings));
    if (!c.length) throw new FillError(`no place for ${it.item}`);
    c[rng.below(c.length)].item = it.item;
  }
}
