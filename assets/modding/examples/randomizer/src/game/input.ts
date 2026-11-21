// The mod's settings (mod.json) as the generator's input: a preset, then each setting not left at "Preset" as OoT
// Randomizer's own setting and value, then the "More OoTR settings" JSON. Pure, so the tests can check every row.

import type { SeedInput, Settings } from "../engine/index.js";

/** a choice row's options after "Preset": [OoTR setting, its value for each option] */
const CHOICES: Record<string, [string, unknown[]]> = {
  logic: ["logic_rules", ["glitchless", "none"]],
  reachable: ["reachable_locations", ["all", "beatable"]],
  bridge: ["bridge", ["open", "vanilla", "stones", "medallions", "dungeons", "tokens", "hearts"]],
  ganon_bk: ["shuffle_ganon_bosskey", ["remove", "vanilla", "dungeon", "keysanity", "on_lacs", "stones", "medallions", "dungeons", "tokens", "hearts"]],
  forest: ["open_forest", ["open", "closed_deku", "closed"]],
  door: ["open_door_of_time", ["open", "sot", "oot_sot", "stones", "stones_sot"]],
  fountain: ["zora_fountain", ["closed", "adult", "open"]],
  fortress: ["gerudo_fortress", ["normal", "fast", "open"]],
  kakariko: ["open_kakariko", ["closed", "zelda", "open"]],
  small_keys: ["shuffle_smallkeys", ["vanilla", "dungeon", "any_dungeon", "overworld", "keysanity", "remove"]],
  boss_keys: ["shuffle_bosskeys", ["vanilla", "dungeon", "any_dungeon", "overworld", "keysanity", "remove"]],
  kokiri_sword: ["shuffle_kokiri_sword", [true, false]],
  songs: ["shuffle_song_items", ["vanilla", "song", "dungeon", "any"]],
  tokens: ["tokensanity", ["off", "dungeons", "overworld", "all"]],
  freestanding: ["shuffle_freestanding_items", ["off", "all", "overworld", "dungeons"]],
  shops: ["shopsanity", ["off", "0", "1", "2", "3", "4", "random"]],
  scrubs: ["shuffle_scrubs", ["off", "low", "regular", "random"]],
  cows: ["shuffle_cows", [false, true]],
  item_pool: ["item_pool_value", ["plentiful", "balanced", "scarce", "minimal"]],
  starting_age: ["starting_age", ["child", "adult", "random"]],
  hints: ["hint_dist", ["tournament", "league", "sgl", "balanced", "strong", "very_strong", "scrubs", "important_checks", "useless"]],
  clear_hints: ["clearer_hints", [true, false]],
};

export const PRESET_OPTIONS = ["Default", "S9 Tournament", "League S9", "SGL 2026 Tournament", "Scrub Tournament", "Easy Mode",
  "Hell Mode", "DDR Weekly (2023-06-12)", "Co-Op Tournament Season 3"];

const MAPS_SETTING = ["vanilla", "dungeon", "any_dungeon", "overworld", "keysanity", "startwith", "remove"];

function list(text: unknown): string[] | null {
  const t = String(text ?? "").trim();
  if (t === "" || t === "preset") return null;
  if (t === "none") return [];
  return t.split(",").map((x) => x.trim()).filter((x) => x);
}

export interface Read {
  input: SeedInput | null;
  problems: string[];
}

/** settings: the mod's settings by id (settings.get's values) */
export function inputOf(get: (id: string) => unknown): Read {
  const problems: string[] = [];
  const text = String(get("seed") ?? "").trim();
  if (!text) return { input: null, problems };
  const overrides: Settings = {};
  for (const [id, [setting, values]] of Object.entries(CHOICES)) {
    const i = Number(get(id) ?? 0);
    if (i > 0 && i <= values.length) overrides[setting] = values[i - 1];
  }
  const maps = Number(get("maps") ?? 0);
  if (maps > 0) overrides.shuffle_map = overrides.shuffle_compass = MAPS_SETTING[maps - 1];
  const bridgeCount = Number(get("bridge_count") ?? 0);
  if (bridgeCount > 0) {
    const b = String(overrides.bridge ?? "");
    for (const k of ["stones", "medallions", "rewards", "tokens", "hearts"])
      if (b === k || (b === "dungeons" && k === "rewards") || b === "") overrides[`bridge_${k}`] = bridgeCount;
  }
  const bkCount = Number(get("ganon_bk_count") ?? 0);
  if (bkCount > 0) for (const k of ["stones", "medallions", "rewards", "tokens", "hearts"]) overrides[`ganon_bosskey_${k}`] = bkCount;
  const trials = Number(get("trials") ?? -1);
  if (trials >= 0) overrides.trials = trials;
  const tricks = list(get("tricks"));
  if (tricks) overrides.allowed_tricks = tricks;
  const excluded = list(get("excluded"));
  if (excluded) overrides.disabled_locations = excluded;
  const starting = list(get("starting"));
  if (starting) { overrides.starting_inventory = starting; overrides.starting_equipment = []; overrides.starting_songs = []; }
  const custom = String(get("custom") ?? "{}").trim() || "{}";
  try {
    const c = JSON.parse(custom) as unknown;
    if (!c || typeof c !== "object" || Array.isArray(c)) problems.push("More OoTR settings is not a JSON object: left out");
    else Object.assign(overrides, c);
  } catch {
    problems.push("More OoTR settings is not JSON: left out");
  }
  const preset = PRESET_OPTIONS[Number(get("preset") ?? 0)] ?? "Default";
  return {
    input: { text, preset, overrides, mode: Number(get("mode") ?? 0) === 1 ? "full" : "game", race: !!get("race") },
    problems,
  };
}
