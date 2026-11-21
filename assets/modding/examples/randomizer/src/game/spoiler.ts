// The spoiler log: OoT Randomizer's spoiler as JSON (its keys: ":version", ":seed", ":hash", "settings",
// "starting_items", "locations", ":playthrough", ":woth_locations", ":barren_regions", "gossip_stones"), with what
// this mod adds: each location's kind (shuffled, or the game's own), the warnings, and how the game's checks bound.

import type { Seed } from "../engine/index.js";
import { HINT_AREAS } from "../data/ootr-hint-areas.js";
import type { Binding } from "./bind.js";

const AREA_NAME = new Map(HINT_AREAS.map((a) => [a[0], a[3]]));

export function spoiler(seed: Seed, binding: Binding | null): Record<string, unknown> {
  const locations: Record<string, string> = {};
  const kinds: Record<string, string> = {};
  for (const p of seed.placements) {
    locations[p.location] = p.price !== undefined ? `${p.item} (${p.price} rupees)` : p.item;
    if (p.kind !== "shuffled") kinds[p.location] = p.kind;
  }
  const playthrough: Record<string, Record<string, string>> = {};
  seed.spheres.forEach((sphere, i) => { playthrough[String(i + 1)] = Object.fromEntries(sphere.map((x) => [x.location, x.item])); });
  const stones: Record<string, { type: string; text: string }> = {};
  for (const h of seed.hints) for (const st of h.stones) stones[st] = { type: h.type, text: h.text.replace(/#/g, "") };
  return {
    ":version": `Longshot randomizer generator ${seed.generator} (OoT Randomizer 9.1 logic)`,
    ":seed": seed.text,
    ":digest": seed.digest,
    ":hash": seed.icons,
    ":mode": seed.mode,
    ":preset": seed.preset,
    ":attempts": seed.attempts,
    settings: seed.settings,
    adjusted_settings: seed.adjusted,
    warnings: seed.warnings,
    starting_age: seed.startingAge,
    starting_items: seed.startingItems,
    trials: seed.activeTrials,
    locations,
    location_kinds: kinds,
    ":playthrough": playthrough,
    ":woth_locations": Object.fromEntries(seed.required.map((l) => [l, locations[l]])),
    ":barren_regions": seed.barren.map((a) => AREA_NAME.get(a) ?? a),
    gossip_stones: stones,
    binding: binding ? {
      bound: Object.keys(binding.placement).length,
      groups: binding.groups,
      unbound: binding.unboundLocations,
      report: binding.report,
    } : null,
  };
}

export function spoilerText(seed: Seed, binding: Binding | null): string {
  return JSON.stringify(spoiler(seed, binding), null, 1);
}
