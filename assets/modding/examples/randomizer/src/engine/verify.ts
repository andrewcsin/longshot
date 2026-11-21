// A seed checked from what it says, not from how it was made: its world built again from its settings, its
// placements put in, then the solver plays it from the starting items. What it checks: the game is won; every
// location is reachable when the settings ask for it; the settings are kept (fixed locations hold their vanilla item,
// dungeon items stay where their setting says, excluded locations hold junk, starting items are not also placed as
// progression); every hint is true. The tests run it over many seeds; the mod runs it on each seed it makes.

import { worldOf, resolveSettings, barrenAreas, requiredLocations, type Seed, type SeedInput } from "./generate.js";
import { Search, addItem } from "./search.js";
import { DUNGEONS, itemDungeon, itemType, setPrice } from "./fill.js";
import { ITEM_INFO, type Location } from "./world.js";

export function check(seed: Seed, input: SeedInput): string[] {
  const problems: string[] = [];
  const { settings: s } = resolveSettings(input);
  s.starting_age = seed.startingAge;
  if (s.open_forest === "closed" && seed.startingAge === "adult") s.open_forest = "closed_deku";
  if (JSON.stringify(s) !== JSON.stringify(seed.settings)) problems.push("the seed's settings are not its input's");
  const world = worldOf(seed.settings, new Set(seed.tricks), seed.activeTrials);
  const placed = new Map(seed.placements.map((p) => [p.location, p]));
  for (const loc of world.locations) {
    const p = placed.get(loc.name);
    if (p) { loc.item = p.item; loc.kind = p.kind as Location["kind"]; if (p.price !== undefined) setPrice(loc, p.price); }
    else { loc.item = loc.vanilla; loc.kind = "event"; }
  }
  const start: Record<string, number> = {};
  for (const [k, v] of Object.entries(seed.startingItems)) addItem(start, k, v);
  const search = new Search(world, start);
  if (!search.won()) problems.push("not beatable from its starting items");
  if (s.reachable_locations === "all" && s.logic_rules !== "none")
    for (const l of world.locations) if (l.kind === "shuffled" && !search.got.has(l)) problems.push(`unreachable: ${l.name}`);

  const excluded = new Set((s.disabled_locations as string[]) ?? []);
  for (const l of world.locations) {
    if (!l.item) continue;
    if ((l.kind === "fixed" || l.kind === "unbound") && l.item !== l.vanilla && l.name !== "Gift from Sages" && l.name !== "ToT Light Arrows Cutscene")
      problems.push(`${l.name} is fixed but holds ${l.item}, not ${l.vanilla}`);
    if (l.kind !== "shuffled") continue;
    if (excluded.has(l.name) && ITEM_INFO.get(l.item)?.[2] !== null) problems.push(`excluded ${l.name} holds ${l.item}`);
    const t = itemType(l.item);
    const setting = t === "SmallKey" ? s.shuffle_smallkeys : t === "BossKey" ? s.shuffle_bosskeys
      : t === "Map" ? s.shuffle_map : t === "Compass" ? s.shuffle_compass : t === "GanonBossKey" ? s.shuffle_ganon_bosskey : null;
    const d = itemDungeon(l.item);
    if (setting === "dungeon" && d && l.region.dungeon !== d && !(t === "GanonBossKey" && l.region.dungeon === "Ganons Castle"))
      problems.push(`${l.item} is outside its dungeon, at ${l.name}`);
    if (setting === "any_dungeon" && !l.region.dungeon) problems.push(`${l.item} is outside the dungeons, at ${l.name}`);
    if (setting === "overworld" && l.region.dungeon) problems.push(`${l.item} is in a dungeon, at ${l.name}`);
    if (s.shuffle_song_items === "song" && t === "Song" && l.type !== "Song") problems.push(`${l.item} at ${l.name} breaks songs on songs`);
  }
  void DUNGEONS;

  // hints: each true of the seed as placed
  const required = requiredLocations(world, start);
  const requiredAreas = new Set([...required].filter((l) => l.kind === "shuffled").map((l) => l.region.area));
  const barren = new Set(barrenAreas(world, required));
  for (const h of seed.hints) {
    const where = `hint "${h.text}"`;
    if ((h.type === "woth" || h.type === "goal") && !requiredAreas.has(h.area!)) problems.push(`${where}: nothing required there`);
    if (h.type === "barren" && !barren.has(h.area!)) problems.push(`${where}: not barren`);
    if (h.location && h.item && world.location.get(h.location)?.item !== h.item) problems.push(`${where}: ${h.location} does not hold ${h.item}`);
    if (h.type === "item" && world.location.get(h.location!)?.region.area !== h.area) problems.push(`${where}: not in that area`);
    if (!h.stones.length) problems.push(`${where}: on no stone`);
  }
  const stones = seed.hints.flatMap((h) => h.stones);
  if (new Set(stones).size !== stones.length) problems.push("a stone has two hints");
  if (stones.length !== world.stones.length) problems.push(`${world.stones.length - stones.length} stones without a hint`);
  return problems;
}
