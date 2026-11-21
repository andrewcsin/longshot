// Binding OoTR's locations to the game's own placements, from what the game says at run time.
//
// The mod holds no table of the game's checks: placement ids are the game's data. Instead it reads each map's
// placements (content.read.placements, filtered to those with a drop) and matches them to OoTR's drop locations by
// two facts it can know without the game's files: the map an OoTR hint area is in (the remake's map names, as
// Longshot already names them: assets/modding/system/discord's areas), and the kind of the drop (a key, a map, a piece of
// heart, a blue rupee: names.ts). Within a group of maps, the locations and the placements of one kind are bound
// when there are as many of each; one of each is bound for sure, several are bound together (the logic then asks of
// each that every one of them be reachable, as the player cannot tell which placement is which), and a kind whose
// counts differ binds nothing (those locations keep the game's own item, and the logic counts none of them).

import { dropClass, itemClass } from "./names.js";

/** The remake's maps, grouped by what OoTR's hint areas cover (a map lists both ages, or none for a dungeon) */
export const MAP_GROUPS: Record<string, string[]> = {
  KokiriForest: ["KokiriForest_Child", "KokiriForest_Adult"],
  LostWood: ["LostWood_Child", "LostWood_Adult"],
  SacredForestMeadow: ["SacredForestMeadow_Child", "SacredForestMeadow_Adult", "WolfosStage"],
  HyruleField: ["HyruleField_Child", "HyruleField_Adult"],
  Market: ["Market_Child", "Market_Adult"],
  Castle: ["HyruleCastle", "GanonCastle"],
  Kakariko: ["KakarikoVillage_Child", "KakarikoVillage_Adult", "KakarikoVillage_Adult_Alternative"],
  Graveyard: ["Graveyard_Child", "Graveyard_Adult"],
  DeathMountainTrail: ["DeathMountainTrail_Child", "DeathMountainTrail_Adult"],
  GoronCity: ["GoronCity_Child", "GoronCity_Adult"],
  DeathMountainCrater: ["DeathMountainCrater_Child", "DeathMountainCrater_Adult"],
  ZoraRiver: ["ZoraRiver_Child", "ZoraRiver_Adult"],
  ZoraDomain: ["ZoraDomain_Child", "ZoraDomain_Adult", "ZoraDomain_Adult_Alternative"],
  ZoraFountain: ["ZoraFountain_Child", "ZoraFountain_Adult"],
  GerudoValley: ["GerudoValley_Child", "GerudoValley_Adult"],
  GerudoFortress: ["GerudoFortress_Adult", "GerudoThiefStage"],
  Wasteland: ["HountedWasteland_Child", "HountedWasteland_Adult"],
  Colossus: ["DesertColossus_Child", "DesertColossus_Adult"],
  DekuTree: ["InsideTheDekuTree", "GohmaStage"],
  DodongosCavern: ["DodongoCavern", "DodongoStage"],
  Jabu: ["InsideJabuJabuBelly", "BarinadeStage", "BigOctoStage"],
  ForestTemple: ["ForestTemple", "PhantomGanonStage", "MegStage", "StalfosStage"],
  FireTemple: ["FireTemple", "VolvagiaStage", "FlareDancerStage"],
  WaterTemple: ["WaterTemple", "MorphaStage", "DarkLinkStage"],
  // (Dead Hand's room is one map for the well and the shadow temple: the two are one group)
  ShadowAndWell: ["ShadowTemple", "BongoBongoStage", "BottomOfTheWell", "DeadHandStage"],
  SpiritTemple: ["SpiritTemple", "TwinrovaStage", "NaboruStage", "IronKnuckleBlackStage", "IronKnuckleWhiteStage"],
  IceCavern: ["IceCavern"],
  GerudoTrainingGround: ["GerudoTrainingGround", "DinolfosStage", "LizalfosStage"],
  GanonsCastle: ["InsideGanonCastle", "GanondorfStage", "GanonStage", "CrumblingGanonCastle", "FinalBattleField"],
};

/** OoTR's hint areas (src/data/ootr-hint-areas.ts) in the groups above. Lon Lon Ranch and Lake Hylia have no maps of
 *  their own in the remake's list: they are taken to be in Hyrule Field's (to be confirmed in a game run) */
export const AREA_GROUP: Record<string, string> = {
  KOKIRI_FOREST: "KokiriForest", LOST_WOODS: "LostWood", SACRED_FOREST_MEADOW: "SacredForestMeadow",
  HYRULE_FIELD: "HyruleField", LON_LON_RANCH: "HyruleField", LAKE_HYLIA: "HyruleField",
  MARKET: "Market", TEMPLE_OF_TIME: "Market", CASTLE_GROUNDS: "Castle", HYRULE_CASTLE: "Castle", OUTSIDE_GANONS_CASTLE: "Castle",
  KAKARIKO_VILLAGE: "Kakariko", GRAVEYARD: "Graveyard", DEATH_MOUNTAIN_TRAIL: "DeathMountainTrail", GORON_CITY: "GoronCity",
  DEATH_MOUNTAIN_CRATER: "DeathMountainCrater", ZORA_RIVER: "ZoraRiver", ZORAS_DOMAIN: "ZoraDomain", ZORAS_FOUNTAIN: "ZoraFountain",
  GERUDO_VALLEY: "GerudoValley", GERUDO_FORTRESS: "GerudoFortress", THIEVES_HIDEOUT: "GerudoFortress",
  HAUNTED_WASTELAND: "Wasteland", DESERT_COLOSSUS: "Colossus",
  DEKU_TREE: "DekuTree", DODONGOS_CAVERN: "DodongosCavern", JABU_JABUS_BELLY: "Jabu", FOREST_TEMPLE: "ForestTemple",
  FIRE_TEMPLE: "FireTemple", WATER_TEMPLE: "WaterTemple", SHADOW_TEMPLE: "ShadowAndWell", BOTTOM_OF_THE_WELL: "ShadowAndWell",
  SPIRIT_TEMPLE: "SpiritTemple", ICE_CAVERN: "IceCavern", GERUDO_TRAINING_GROUND: "GerudoTrainingGround",
  INSIDE_GANONS_CASTLE: "GanonsCastle", GANONDORFS_CHAMBER: "GanonsCastle",
};

export const ALL_MAPS: string[] = Object.values(MAP_GROUPS).flat();

/** A placement as read.placements answers it */
export interface Placed {
  id: string;
  actor: string;
  layer: string;
  position: [number, number, number];
  params: Record<string, unknown>;
}

/** An OoTR location that is a drop in the game: its name, its hint area, its vanilla item */
export interface DropLocation {
  name: string;
  area: string;
  vanilla: string;
}

export interface Binding {
  /** OoTR location -> the placement id its reward goes to */
  placement: Record<string, string>;
  /** OoTR location -> the map its placement is in */
  map: Record<string, string>;
  /** locations bound together (several of one kind in one group of maps) */
  groups: string[][];
  /** OoTR item -> the game's actor its vanilla drop named (learned: what a reward gives for that item) */
  learned: Record<string, string>;
  /** per group of maps and kind: how many locations, how many placements, whether they bound */
  report: { group: string; kind: string; locations: number; placements: number; bound: boolean }[];
  /** a short digest of what bound (for the seed's hash: racers whose games bind differently see other icons) */
  unboundLocations: string[];
}

/** the drop a placement names (its overwrite, else its own) */
export function dropOf(p: Placed): string | null {
  const v = p.params.Drop__OverwriteDropActor ?? p.params.Drop__DropActor;
  return typeof v === "string" && v ? v : null;
}

export function bind(locations: DropLocation[], placements: Record<string, Placed[] | null>): Binding {
  const out: Binding = { placement: {}, map: {}, groups: [], learned: {}, report: [], unboundLocations: [] };
  const byGroup = new Map<string, DropLocation[]>();
  for (const l of locations) {
    const g = AREA_GROUP[l.area];
    if (!g) { out.unboundLocations.push(l.name); continue; }
    if (!byGroup.has(g)) byGroup.set(g, []);
    byGroup.get(g)!.push(l);
  }
  for (const [group, maps] of Object.entries(MAP_GROUPS)) {
    // the group's placements with a drop, one each (a chest in both ages' files under one id is one place)
    const seen = new Map<string, { p: Placed; map: string }>();
    for (const map of maps) for (const p of placements[map] ?? []) if (dropOf(p) && !seen.has(p.id)) seen.set(p.id, { p, map });
    const physical = new Map<string, { p: Placed; map: string }[]>();
    for (const x of seen.values()) {
      const k = dropClass(dropOf(x.p)!);
      if (!physical.has(k)) physical.set(k, []);
      physical.get(k)!.push(x);
    }
    const logical = new Map<string, DropLocation[]>();
    for (const l of byGroup.get(group) ?? []) {
      const k = itemClass(l.vanilla);
      if (!logical.has(k)) logical.set(k, []);
      logical.get(k)!.push(l);
    }
    const kinds = new Set([...physical.keys(), ...logical.keys()]);
    for (const kind of [...kinds].sort()) {
      const ls = (logical.get(kind) ?? []).slice().sort((a, b) => (a.name < b.name ? -1 : 1));
      const ps = (physical.get(kind) ?? []).slice().sort((a, b) => (a.p.id < b.p.id ? -1 : 1));
      const bound = ls.length > 0 && ls.length === ps.length;
      out.report.push({ group, kind, locations: ls.length, placements: ps.length, bound });
      if (!bound) { for (const l of ls) out.unboundLocations.push(l.name); continue; }
      ls.forEach((l, i) => {
        out.placement[l.name] = ps[i].p.id;
        out.map[l.name] = ps[i].map;
        out.learned[l.vanilla] ??= dropOf(ps[i].p)!;
      });
      if (ls.length > 1) out.groups.push(ls.map((l) => l.name));
    }
  }
  out.unboundLocations.sort();
  return out;
}
