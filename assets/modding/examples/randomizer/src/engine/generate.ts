// A seed from its text and settings: the world, the pool, the fill (tried again with the next numbers when it fails),
// the proof that it is beatable (the playthrough), what is required (the way of the hero), the barren areas, the
// hints and the hash. Deterministic: the same input gives the same seed, in Node and in the game.

import { buildWorld, type Location, type World } from "./world.js";
import { constrain, defaults, preset, startingItems, FULL, GAME, TRICK_NAMES, type Adjusted, type Capabilities, type Settings } from "./settings.js";
import { makePool, fillRestrictive, fastFill, FillError, itemType, type Pool } from "./fill.js";
import { Search, addItem, removeItem, countedItem } from "./search.js";
import { Rng, sha256, utf8, hex } from "./rng.js";
import { makeHints, type Hint } from "./hints.js";

export const GENERATOR_VERSION = "1";

export interface SeedInput {
  /** the seed's text: the same text and settings give the same seed */
  text: string;
  preset?: string;
  /** OoTR settings over the preset's */
  overrides?: Settings;
  /** "game": what Longshot's API can carry out today; "full": everything OoTR shuffles */
  mode?: "game" | "full";
  /** the drop locations the game run bound to placements (null: all, as with no game) */
  available?: string[] | null;
  /** locations bound together (one of n same drops in one map) */
  groups?: string[][];
  race?: boolean;
}

export interface Placement {
  location: string;
  item: string;
  kind: string;
  type: string;
  area: string;
  /** a shop slot's price */
  price?: number;
  /** the location's own item in the game (what an event gives there: a song's) */
  vanilla?: string;
}

export interface Seed {
  generator: string;
  text: string;
  digest: string;
  icons: string[];
  race: boolean;
  mode: string;
  preset: string;
  settings: Settings;
  adjusted: Adjusted[];
  warnings: string[];
  startingAge: string;
  /** the starting items, as the logic counts them (with keys a setting removed) */
  startingItems: Record<string, number>;
  /** what the game is given at a new playthrough: the starting items but the keys the logic alone counts (OoTR's Fire
   *  Temple door, the game's own key layouts), and with keys removed ("remove") each dungeon's keys and boss key */
  grants: Record<string, number>;
  activeTrials: string[];
  tricks: string[];
  placements: Placement[];
  /** the playthrough: in each sphere, the required items found */
  spheres: { location: string; item: string }[][];
  /** locations holding an item required to win */
  required: string[];
  /** hint areas with no required item and no major item */
  barren: string[];
  hints: Hint[];
  allReachable: boolean;
  attempts: number;
  /** milliseconds spent: the fill (all attempts), the playthrough, the hints */
  ms: { fill: number; playthrough: number; hints: number };
}

/** OoTR's 32 hash icons' items (the five are drawn from the seed's digest) */
export const HASH_ICONS = ["Deku Stick", "Deku Nut", "Bow", "Slingshot", "Fairy Ocarina", "Bombchu", "Longshot", "Boomerang",
  "Lens of Truth", "Beans", "Megaton Hammer", "Bottled Fish", "Bottled Milk", "Mask of Truth", "SOLD OUT", "Cucco",
  "Mushroom", "Saw", "Frog", "Master Sword", "Mirror Shield", "Kokiri Tunic", "Hover Boots", "Silver Gauntlets",
  "Gold Scale", "Stone of Agony", "Skull Token", "Heart Container", "Boss Key", "Compass", "Map", "Big Magic"];

function canonical(v: unknown): string {
  if (Array.isArray(v)) return "[" + v.map(canonical).join(",") + "]";
  if (v && typeof v === "object") return "{" + Object.keys(v).sort().map((k) => JSON.stringify(k) + ":" + canonical((v as Record<string, unknown>)[k])).join(",") + "}";
  return JSON.stringify(v ?? null);
}

/** The world of a seed's settings (the facts OoTR's rules read besides the settings) */
export function worldOf(s: Settings, tricks: Set<string>, activeTrials: string[]): World {
  const start = startingItems(s);
  if (!s.shuffle_individual_ocarina_notes)   // (OoTR: with the notes not shuffled, Link has every button)
    for (const [name, , , special] of ITEMS) if (special?.ocarina_button) start.set(name, 1);
  const trialNames = ["Forest", "Fire", "Water", "Spirit", "Shadow", "Light"];
  return buildWorld(s, tricks, {
    keysanity: ["keysanity", "remove", "any_dungeon", "overworld", "regional"].includes(String(s.shuffle_smallkeys)),
    entrance_shuffle: false,
    skip_child_zelda: (start.get("Zeldas Letter") ?? 0) > 0,
    skipped_trials: Object.fromEntries(trialNames.map((t) => [t, !activeTrials.includes(t)])),
    selected_adult_trade_item: "",
    disable_trade_revert: !!s.adult_trade_shuffle,
  });
}

export function resolveSettings(input: SeedInput): { settings: Settings; adjusted: Adjusted[]; caps: Capabilities; presetName: string } {
  const presetName = input.preset ?? "Default";
  const s = presetName === "Default" ? defaults() : preset(presetName);
  for (const [k, v] of Object.entries(input.overrides ?? {})) s[k] = v;
  const caps = input.mode === "full" ? FULL : GAME;
  const adjusted = constrain(s, caps);
  return { settings: s, adjusted, caps, presetName };
}

/** The seed, made at once */
export function generate(input: SeedInput): Seed {
  const steps = generateSteps(input);
  for (;;) {
    const r = steps.next();
    if (r.done) return r.value;
  }
}

/**
 * The seed, step by step: a generator that yields (the step's name) between its steps (the world built, each fill
 * attempt, each part of the playthrough), so a worker can answer its mod between them and keep each message's
 * handling short; its return value is the seed.
 */
export function* generateSteps(input: SeedInput): Generator<string, Seed, void> {
  const { settings: s, adjusted, caps, presetName } = resolveSettings(input);
  const tricks = new Set(((s.allowed_tricks as string[]) ?? []).filter((t) => TRICK_NAMES.has(t)));
  const excluded = new Set((s.disabled_locations as string[]) ?? []);
  const available = input.available ? new Set(input.available) : null;
  const race = !!input.race;
  const digestBytes = sha256(utf8(canonical({
    generator: GENERATOR_VERSION, text: input.text, mode: input.mode ?? "game", race,
    settings: s, available: available ? [...available].sort() : null, groups: (input.groups ?? []).map((g) => g.slice().sort()).sort(),
  })));
  const digest = hex(digestBytes);
  const icons = [0, 1, 2, 3, 4].map((i) => HASH_ICONS[digestBytes[16 + i] % 32]);
  const rng = new Rng(digestBytes);
  const warnings: string[] = [];

  // the starting age, and the world facts OoTR's rules read
  let age = String(s.starting_age);
  if (age === "random") {
    age = rng.below(2) ? "adult" : "child";
    // (an adult start behind a Door of Time that needs the stones cannot be won: the stones are child Link's)
    if (s.open_forest === "closed" || String(s.open_door_of_time).startsWith("stones")) age = "child";
  }
  s.starting_age = age;
  if (s.open_forest === "closed" && age === "adult") s.open_forest = "closed_deku";
  const start = startingItems(s);
  if (!s.shuffle_individual_ocarina_notes)   // (OoTR: with the notes not shuffled, Link has every button)
    for (const [name, , , special] of ITEMS) if (special?.ocarina_button) start.set(name, 1);
  // what OoTR's item pool gives the starting state (ItemPool.py)
  if (s.scarecrow_behavior === "free") start.set("Scarecrow Song", 1);
  if (s.no_epona_race) start.set("Epona", 1);
  const keysanity = ["keysanity", "remove", "any_dungeon", "overworld", "regional"].includes(String(s.shuffle_smallkeys));
  // (OoTR's ROM opens the Fire Temple's first locked door, and its logic counts a key for that door. The game keeps
  //  the door locked; so in the game's mode the Fire Temple's keys stay where the game has them, a layout the game
  //  itself is won with, and the logic is given OoTR's key for its door)
  if (!keysanity) start.set("Small Key (Fire Temple)", 1);
  const trialNames = ["Forest", "Fire", "Water", "Spirit", "Shadow", "Light"];
  const activeTrials = rng.shuffle(trialNames.slice()).slice(0, Number(s.trials)).sort();
  const world = worldOf(s, tricks, activeTrials);
  yield "world";
  if (world.unknownNames.length) warnings.push(`names of OoTR's other logics read as false: ${world.unknownNames.join(", ")}`);
  for (const g of input.groups ?? []) {
    const locs = g.map((n) => world.location.get(n)).filter((l): l is Location => !!l);
    for (const l of locs) l.group = locs;
  }

  // fill, trying again with the next numbers when a placement finds no room (as OoTR)
  const t0 = Date.now();
  let attempts = 0, pool: Pool | null = null, startCount: Record<string, number> = {};
  let startFinal = new Map(start);
  for (;;) {
    attempts++;
    if (attempts > 1) yield "fill";
    const startNow = new Map(start);
    startFinal = startNow;
    pool = makePool(world, caps, startNow, excluded, available, rng, (w) => warnings.push(w));
    restoreGroups(world, input.groups ?? []);
    if (!caps.worldFlags) vanillaKeyDungeons(world, pool, startNow);
    startCount = {};
    for (const [k, v] of startNow) addItem(startCount, k, v);
    const shuffled = world.locations.filter((l) => l.kind === "shuffled");
    try {
      // dungeon items, then songs, then progression, all with the assumed fill; the rest at random
      const dung = pool.dungeonItems.map((d) => ({ item: d.item, where: d.where === "keysanity" ? null : d.where }));
      const isReward = (it: string) => itemType(it) === "DungeonReward";
      const rewards = pool.progression.filter(isReward).map((item) => ({ item, where: null }));
      const prog = pool.progression.filter((it) => !isReward(it)).map((item) => ({ item, where: null }));
      if (rewards.length) fillRestrictive(world, rng, startNow, rewards, [...pool.progression.filter((it) => !isReward(it)), ...pool.songs, ...pool.dungeonItems.map((d) => d.item)], shuffled);
      const songs = pool.songs.map((item) => ({ item, where: null }));
      const progItems = prog.map((p) => p.item);
      fillRestrictive(world, rng, startNow, dung, [...progItems, ...pool.songs], shuffled);
      if (songs.length) fillRestrictive(world, rng, startNow, songs, progItems, shuffled);
      fillRestrictive(world, rng, startNow, prog, [], shuffled);
      fastFill(world, rng, pool.rest.map((item) => ({ item, where: null })), shuffled);
      const final = new Search(world, startCount);
      if (!final.won()) {
        const lost = world.locations.filter((l) => l.item && !final.got.has(l) && ITEM_INFO.get(l.item)?.[2] === true).map((l) => `${l.item} at ${l.name}`);
        throw new FillError(`not beatable (out of reach: ${lost.slice(0, 6).join("; ")})`);
      }
      if (s.reachable_locations === "all" && s.logic_rules !== "none") {
        const missed = world.locations.filter((l) => l.kind === "shuffled" && !final.got.has(l));
        if (missed.length) throw new FillError(`unreachable: ${missed.slice(0, 3).map((l) => l.name).join(", ")}`);
      }
      break;
    } catch (e) {
      if (!(e instanceof FillError) || attempts >= 20) throw new Error(`no seed after ${attempts} tries: ${(e as Error).message}`);
    }
  }

  // the playthrough: spheres of the items that matter, and what is required
  const t1 = Date.now();
  const final = new Search(world, startCount);
  yield "filled";
  const required = yield* requiredSteps(world, startCount);
  const sphereList: { location: string; item: string }[][] = [];
  new Search(world, startCount, {
    spheres: true,
    onCollect: (loc, round) => {
      if (!required.has(loc)) return;
      while (sphereList.length < round) sphereList.push([]);
      sphereList[round - 1].push({ location: loc.name, item: loc.item! });
    },
  });
  const spheres = sphereList.filter((x) => x.length);
  const barren = barrenAreas(world, required);
  const t2 = Date.now();
  yield "playthrough";
  const hints = makeHints(world, rng, required, barren, String(s.hint_dist), String(s.clearer_hints) === "true" || s.clearer_hints === true);

  const placements: Placement[] = world.locations.filter((l) => l.item !== null && l.kind !== "event")
    .map((l) => ({ location: l.name, item: l.item!, kind: l.kind, type: l.type, area: l.region.area, ...(l.price !== null ? { price: l.price } : {}),
      ...(l.vanilla ? { vanilla: l.vanilla } : {}) }));
  const startItems: Record<string, number> = {};
  for (const [k, v] of startFinal) startItems[k] = v;
  const grants: Record<string, number> = {};
  for (const [k, v] of Object.entries(startItems)) if (!/^Small Key \(/.test(k)) grants[k] = v;
  if (String(s.shuffle_smallkeys) === "remove" || String(s.shuffle_bosskeys) === "remove")
    for (const l of world.locations) {
      if (!l.vanilla) continue;
      if (String(s.shuffle_smallkeys) === "remove" && /^Small Key \(/.test(l.vanilla)) grants[l.vanilla] = (grants[l.vanilla] ?? 0) + 1;
      if (String(s.shuffle_bosskeys) === "remove" && /^Boss Key \((?!Ganons)/.test(l.vanilla)) grants[l.vanilla] = 1;
    }
  if (String(s.shuffle_ganon_bosskey) === "remove") grants["Boss Key (Ganons Castle)"] = 1;
  return {
    generator: GENERATOR_VERSION, text: input.text, digest, icons, race, mode: input.mode ?? "game", preset: presetName,
    settings: s, adjusted, warnings, startingAge: age, startingItems: startItems, grants, activeTrials, tricks: [...tricks].sort(),
    placements, spheres,
    required: [...required].map((l) => l.name), barren, hints,
    allReachable: world.locations.every((l) => l.kind !== "shuffled" || final.got.has(l)), attempts,
    ms: { fill: t1 - t0, playthrough: t2 - t1, hints: Date.now() - t2 },
  };
}

/**
 * In the game's mode, a dungeon whose small keys all stay where the game has them (none bound, or the setting's
 * vanilla) is the game's own key layout, which the game is won with in the order its designers meant; OoTR's logic
 * counts keys for the worst order a player could open its doors in, and cannot follow some vanilla layouts (the Water
 * Temple's). For such a dungeon the logic holds all of its keys: it never blocks a door there for a key.
 */
function vanillaKeyDungeons(world: World, pool: Pool, start: Map<string, number>): void {
  const placed = new Set([...pool.progression, ...pool.rest, ...pool.dungeonItems.map((d) => d.item)]);
  const keys = new Map<string, number>();
  for (const l of world.locations) if (l.vanilla && /^Small Key \(/.test(l.vanilla)) keys.set(l.vanilla, (keys.get(l.vanilla) ?? 0) + 1);
  for (const [key, n] of keys) if (!placed.has(key)) start.set(key, Math.max(start.get(key) ?? 0, n + 1));
}

function restoreGroups(world: World, groups: string[][]): void {
  for (const g of groups) {
    const locs = g.map((n) => world.location.get(n)).filter((l): l is Location => !!l);
    for (const l of locs) l.group = locs;
  }
}

/** The locations whose item is required: without it (the rest held as placed), the game is not won */
export function requiredLocations(world: World, start: Record<string, number>): Set<Location> {
  const g = requiredSteps(world, start);
  for (;;) {
    const r = g.next();
    if (r.done) return r.value;
  }
}

function* requiredSteps(world: World, start: Record<string, number>): Generator<string, Set<Location>, void> {
  const out = new Set<Location>();
  const winning = new Search(world, start, { until: (s) => s.won() });
  // (only the shuffled places: a fixed place's item is the game's own and every racer knows it; and an item found
  //  more often than the logic ever asks for it is no single place's)
  const copies = new Map<string, number>();
  for (const l of winning.got) if (countedItem(l)) copies.set(l.item!, (copies.get(l.item!) ?? 0) + 1);
  const candidates = [...winning.got].filter((l) => l.kind === "shuffled" && countedItem(l) && isProgression(l.item!)
    && (copies.get(l.item!) ?? 0) <= (world.referenced.get(esc(l.item!)) ?? 1));
  let n = 0;
  for (const loc of candidates) {
    if (++n % 16 === 0) yield "required";
    const s = new Search(world, start, { itemOf: (l) => (l === loc ? null : countedItem(l)), until: (x) => x.won() });
    if (!s.won()) out.add(loc);
  }
  void removeItem;
  return out;
}

import { ITEM_INFO, esc } from "./world.js";
import { ITEMS } from "../data/ootr-items.js";
function isProgression(item: string): boolean {
  return ITEM_INFO.get(item)?.[2] === true;
}

export function isMajor(item: string): boolean {
  const info = ITEM_INFO.get(item);
  if (!info) return false;
  const t = info[1];
  if (["Map", "Compass", "Shop", "Event", "Refill", "Drop"].includes(t)) return false;
  if (["Gold Skulltula Token", "Piece of Heart", "Heart Container", "Piece of Heart (Treasure Chest Game)"].includes(item)) return false;
  return info[2] === true || t === "Song" || t === "SmallKey" || t === "BossKey" || t === "GanonBossKey";
}

/** Hint areas whose shuffled locations hold no required item and no major one (OoTR's barren, "foolish") */
export function barrenAreas(world: World, required: Set<Location>): string[] {
  const areas = new Map<string, Location[]>();
  for (const l of world.locations) {
    if (l.kind !== "shuffled" || l.region.area === "ROOT") continue;
    if (!areas.has(l.region.area)) areas.set(l.region.area, []);
    areas.get(l.region.area)!.push(l);
  }
  const out: string[] = [];
  for (const [area, locs] of areas) if (!locs.some((l) => required.has(l) || isMajor(l.item!))) out.push(area);
  return out.sort();
}

export { FULL, GAME };
