// The seed's settings: OoT Randomizer's own names and values (open_forest: "closed_deku", bridge: "medallions"...),
// from OoTR's defaults, then a preset, then the player's changes. What the game can do today is a separate question
// (capabilities below): a setting the API cannot carry out in the game is set back to what the game does on its own,
// and the seed says so in its warnings.

import { SETTINGS } from "../data/ootr-settings.js";
import { PRESETS } from "../data/ootr-presets.js";
import { TRICKS } from "../data/ootr-tricks.js";

export type Settings = Record<string, unknown>;

/** What the game lets the mod change, per kind of place. "full" is everything OoTR shuffles (the generator's own
 *  mode, for tests and for when the API grows); "game" is what Longshot's API carries out today. */
export interface Capabilities {
  /** chests, freestanding items, boss hearts: rules.rewards (placement drops) */
  drops: boolean;
  /** Gold Skulltula tokens */
  tokens: boolean;
  songs: boolean;
  /** NPCs' gifts, minigames, trades, cutscene items (ocarinas, Great Fairies, Light Arrows) */
  npcs: boolean;
  shops: boolean;
  scrubs: boolean;
  cows: boolean;
  /** dungeon rewards (stones and medallions) */
  bosses: boolean;
  /** the game's own state: open forest / Door of Time / fountain / fortress / Kakariko, the bridge, Ganon's boss key */
  worldFlags: boolean;
  /** the parts of the world's state the API names (world.setState): the forest's exit, the Door of Time, Kakariko's
   *  gate, the trials, Ganon's boss key removed */
  worldStates: boolean;
  startingAge: boolean;
  /** starting items that items.grant can give (pouch items and songs); keys, maps and compasses are not */
  startingItems: boolean;
}

export const FULL: Capabilities = {
  drops: true, tokens: true, songs: true, npcs: true, shops: true, scrubs: true, cows: true, bosses: true,
  worldFlags: true, worldStates: true, startingAge: true, startingItems: true,
};

/** Longshot API 0.1 (docs/modding/rules.md#rewards, items.md, writes.md): drops, songs (an event's give), grants with the
 *  dungeons' items, the starting age and the world's named states */
export const GAME: Capabilities = {
  drops: true, tokens: false, songs: true, npcs: false, shops: false, scrubs: false, cows: false, bosses: false,
  worldFlags: false, worldStates: true, startingAge: true, startingItems: true,
};

/** The presets offered: OoTR's glitchless ones, and OoTR's defaults */
export const PRESET_NAMES = ["Default", "S9 Tournament", "League S9", "SGL 2026 Tournament", "Scrub Tournament",
  "Easy Mode", "Hell Mode", "DDR Weekly (2023-06-12)", "Co-Op Tournament Season 3"] as const;

export function defaults(): Settings {
  const s: Settings = {};
  for (const d of SETTINGS) {
    let v = d.default;
    if (v === undefined || v === null) v = d.kind === "Checkbutton" ? false : d.kind === "MultipleSelect" ? [] : null;
    s[d.name] = v;
  }
  return s;
}

export function preset(name: string): Settings {
  const s = defaults();
  if (name !== "Default") {
    const p = PRESETS[name];
    if (!p) throw new Error(`no preset "${name}"`);
    for (const [k, v] of Object.entries(p)) s[k] = v;
  }
  return s;
}

export const TRICK_NAMES = new Set(TRICKS.map((t) => t[0]));

/** OoTR's starting-item keys (StartingItems.py, MIT) to items: [key, item, how many keys give more of it] */
const STARTING: [string, string, number][] = [
  ["deku_stick", "Deku Stick Capacity", 2], ["deku_nut", "Deku Nut Capacity", 2], ["bombs", "Bomb Bag", 3],
  ["bow", "Bow", 3], ["fire_arrow", "Fire Arrows", 1], ["dins_fire", "Dins Fire", 1], ["slingshot", "Slingshot", 3],
  ["ocarina", "Ocarina", 2], ["bombchus", "Bombchus", 1], ["hookshot", "Progressive Hookshot", 2],
  ["ice_arrow", "Ice Arrows", 1], ["farores_wind", "Farores Wind", 1], ["boomerang", "Boomerang", 1],
  ["lens", "Lens of Truth", 1], ["beans", "Magic Bean", 1], ["megaton_hammer", "Megaton Hammer", 1],
  ["light_arrow", "Light Arrows", 1], ["nayrus_love", "Nayrus Love", 1], ["bottle", "Bottle", 3],
  ["letter", "Rutos Letter", 1], ["pocket_egg", "Pocket Egg", 1], ["pocket_cucco", "Pocket Cucco", 1],
  ["cojiro", "Cojiro", 1], ["odd_mushroom", "Odd Mushroom", 1], ["odd_potion", "Odd Potion", 1],
  ["poachers_saw", "Poachers Saw", 1], ["broken_sword", "Broken Sword", 1], ["prescription", "Prescription", 1],
  ["eyeball_frog", "Eyeball Frog", 1], ["eyedrops", "Eyedrops", 1], ["claim_check", "Claim Check", 1],
  ["weird_egg", "Weird Egg", 1], ["chicken", "Chicken", 1], ["zeldas_letter", "Zeldas Letter", 1],
  ["keaton_mask", "Keaton Mask", 1], ["skull_mask", "Skull Mask", 1], ["spooky_mask", "Spooky Mask", 1],
  ["bunny_hood", "Bunny Hood", 1], ["goron_mask", "Goron Mask", 1], ["zora_mask", "Zora Mask", 1],
  ["gerudo_mask", "Gerudo Mask", 1], ["mask_of_truth", "Mask of Truth", 1],
  ["lullaby", "Zeldas Lullaby", 1], ["eponas_song", "Eponas Song", 1], ["sarias_song", "Sarias Song", 1],
  ["suns_song", "Suns Song", 1], ["song_of_time", "Song of Time", 1], ["song_of_storms", "Song of Storms", 1],
  ["minuet", "Minuet of Forest", 1], ["bolero", "Bolero of Fire", 1], ["serenade", "Serenade of Water", 1],
  ["requiem", "Requiem of Spirit", 1], ["nocturne", "Nocturne of Shadow", 1], ["prelude", "Prelude of Light", 1],
  ["kokiri_sword", "Kokiri Sword", 1], ["giants_knife", "Giants Knife", 1], ["biggoron_sword", "Biggoron Sword", 1],
  ["deku_shield", "Deku Shield", 1], ["hylian_shield", "Hylian Shield", 1], ["mirror_shield", "Mirror Shield", 1],
  ["goron_tunic", "Goron Tunic", 1], ["zora_tunic", "Zora Tunic", 1], ["iron_boots", "Iron Boots", 1],
  ["hover_boots", "Hover Boots", 1], ["magic", "Magic Meter", 2], ["strength", "Progressive Strength Upgrade", 3],
  ["scale", "Progressive Scale", 2], ["wallet", "Progressive Wallet", 3], ["stone_of_agony", "Stone of Agony", 1],
  ["defense", "Double Defense", 1],
];

/** the starting items as a count by item: OoTR's keys ("bow", "bow2" for a second) or item names */
export function startingItems(s: Settings): Map<string, number> {
  const out = new Map<string, number>();
  const keys = [...(s.starting_equipment as string[] ?? []), ...(s.starting_inventory as string[] ?? []),
    ...(s.starting_songs as string[] ?? [])];
  for (const key of keys) {
    const m = /^([a-z_]+?)(\d*)$/.exec(key);
    const e = m && STARTING.find((x) => x[0] === m[1]);
    if (!e) { out.set(key, (out.get(key) ?? 0) + 1); continue; }   // (an item's own name)
    const n = m![2] ? Math.min(Number(m![2]), e[2]) : 1;
    out.set(e[1], Math.max(out.get(e[1]) ?? 0, n));
  }
  const extra = s.starting_items as Record<string, number> | undefined;
  if (extra && typeof extra === "object" && !Array.isArray(extra))
    for (const [k, v] of Object.entries(extra)) out.set(k, (out.get(k) ?? 0) + Number(v));
  return out;
}

/** A setting a seed changed to fit what the game can do, and why */
export interface Adjusted {
  setting: string;
  from: unknown;
  to: unknown;
  why: string;
}

/** What the game does on its own, for each setting the API cannot carry out: [setting, the game's value, why, needs] */
const GAME_VALUES: [string, unknown, string, keyof Capabilities][] = [
  ["open_forest", "closed", "the forest's exits are the game's own (no API for its state)", "worldStates"],
  ["open_door_of_time", "sot", "the Door of Time is the game's own (no API for its state)", "worldStates"],
  ["zora_fountain", "closed", "King Zora is the game's own (no API for his state)", "worldFlags"],
  ["gerudo_fortress", "normal", "the carpenters are the game's own (no API for the fortress's state)", "worldFlags"],
  ["open_kakariko", "closed", "Kakariko's gate is the game's own (no API for its state)", "worldStates"],
  ["bridge", "vanilla", "the rainbow bridge appears as the game makes it (no API for its condition)", "worldFlags"],
  ["shuffle_ganon_bosskey", "vanilla", "Ganon's boss key stays the game's (no API for a key's condition, keys cannot be granted)", "worldStates"],
  ["lacs_condition", "vanilla", "the Light Arrows cutscene is the game's own", "worldFlags"],
  ["trials", 6, "the trials are the game's own (no API for their state)", "worldStates"],
  ["skip_reward_from_rauru", "not_free", "Rauru's reward is the game's own cutscene", "worldFlags"],
  ["starting_age", "child", "a game starts as child (no API for the starting age)", "startingAge"],
  ["shuffle_song_items", "vanilla", "songs are taught by the game's own scripts (rules.rewards covers drops only)", "songs"],
  ["tokensanity", "off", "Gold Skulltula tokens are not placement drops the API can name", "tokens"],
  ["shopsanity", "off", "shops' stock is the game's own (rules.rewards covers drops only)", "shops"],
  ["shuffle_scrubs", "off", "scrubs' sales are the game's own", "scrubs"],
  ["shuffle_cows", false, "cows' milk is the game's own", "cows"],
  ["shuffle_dungeon_rewards", "vanilla", "stones and medallions come from the game's own blue warps", "bosses"],
  ["shuffle_ocarinas", false, "the ocarinas are gifts of the game's own scripts", "npcs"],
  ["shuffle_child_trade", [], "Malon's and Zelda's gifts are the game's own", "npcs"],
  ["adult_trade_shuffle", false, "the trades are the game's own", "npcs"],
  ["shuffle_gerudo_card", false, "the card is a gift of the game's own script", "npcs"],
  ["shuffle_beans", false, "the bean seller is the game's own", "npcs"],
  ["shuffle_expensive_merchants", false, "the merchants are the game's own", "npcs"],
  ["shuffle_frog_song_rupees", false, "the frogs' gifts are the game's own", "npcs"],
  ["shuffle_100_skulltula_rupee", false, "the skulltula house's gifts are the game's own", "npcs"],
  ["shuffle_loach_reward", "off", "the fishing pond's gifts are the game's own", "npcs"],
];

/** Settings the generator does not carry out in any mode (and what it uses instead) */
const NEVER: [string, unknown, string][] = [
  ["logic_rules", "glitchless", "glitched logic is not imported (glitchless or no logic only)"],
  ["shuffle_interior_entrances", "off", "entrance shuffle needs an entrance API"],
  ["shuffle_grotto_entrances", false, "entrance shuffle needs an entrance API"],
  ["shuffle_dungeon_entrances", "off", "entrance shuffle needs an entrance API"],
  ["shuffle_bosses", "off", "boss shuffle needs an entrance API"],
  ["shuffle_overworld_entrances", false, "entrance shuffle needs an entrance API"],
  ["shuffle_gerudo_valley_river_exit", false, "entrance shuffle needs an entrance API"],
  ["shuffle_hideout_entrances", false, "entrance shuffle needs an entrance API"],
  ["shuffle_ganon_tower", false, "entrance shuffle needs an entrance API"],
  ["owl_drops", false, "entrance shuffle needs an entrance API"],
  ["warp_songs", false, "warp song shuffle needs an entrance API"],
  ["spawn_positions", [], "spawn shuffle needs an entrance API"],
  ["mq_dungeons_mode", "vanilla", "the remake has no Master Quest dungeons"],
  ["mq_dungeons_count", 0, "the remake has no Master Quest dungeons"],
  ["empty_dungeons_mode", "none", "not built (pre-completed dungeons)"],
  ["shuffle_pots", "off", "pots are not placements the save keeps (rules.rewards never matches them)"],
  ["shuffle_crates", "off", "crates are not placements the save keeps"],
  ["shuffle_beehives", false, "beehives are not placements the save keeps"],
  ["shuffle_wonderitems", false, "wonderitems are not placements"],
  ["shuffle_silver_rupees", "vanilla", "silver rupees are not built"],
  ["key_rings_choice", "off", "key rings are not built"],
  ["key_rings", [], "key rings are not built"],
  ["shuffle_tcgkeys", "vanilla", "the treasure chest game's keys are the game's own"],
  ["shuffle_hideoutkeys", "vanilla", "the hideout's keys are not built"],
  ["triforce_hunt", false, "triforce hunt is not built"],
  ["dungeon_shortcuts_choice", "off", "dungeon shortcuts need the game's own state"],
  ["dungeon_shortcuts", [], "dungeon shortcuts need the game's own state"],
  ["shuffle_gerudo_fortress_heart_piece", "remove", "as OoTR's default"],
  ["plant_beans", false, "pre-planted beans need the game's own state"],
  ["blue_fire_arrows", false, "blue fire arrows need a new item"],
  ["free_bombchu_drops", true, "as the game"],
  ["shuffle_individual_ocarina_notes", false, "ocarina note shuffle is not built (the notes are new items)"],
  ["shuffle_dungeon_rewards", "vanilla", "dungeon reward shuffle is not built"],
];

const SUPPORTED_SMALLKEYS = ["remove", "vanilla", "dungeon", "keysanity", "any_dungeon", "overworld"];

export function constrain(s: Settings, caps: Capabilities): Adjusted[] {
  const out: Adjusted[] = [];
  const set = (k: string, v: unknown, why: string) => {
    if (JSON.stringify(s[k]) !== JSON.stringify(v)) { out.push({ setting: k, from: s[k], to: v, why }); s[k] = v; }
  };
  for (const [k, v, why] of NEVER) {
    if (k === "logic_rules" && s[k] === "none") continue;
    if (k === "shuffle_dungeon_rewards" && (s[k] === "reward" || s[k] === "vanilla") && caps.bosses) continue;
    if (k === "shuffle_dungeon_rewards" && !caps.bosses) continue;   // (said by GAME_VALUES)
    set(k, v, why);
  }
  for (const [k, v, why, need] of GAME_VALUES) if (!caps[need]) set(k, v, why);
  // (a song location gives what its teacher's event gives: an item of the pouch, never a dungeon's key or map)
  if (!caps.npcs && caps.songs && s.shuffle_song_items === "any") set("shuffle_song_items", "song", "a song's teacher gives songs only in the game");
  // (the world's states the API names, and what of each setting they carry out; the rest is the game's own)
  if (caps.worldStates && !caps.worldFlags) {
    if (s.open_forest === "open") set("open_forest", "closed_deku", "the forest's exit opens; Mido before the Deku Tree stays the game's");
    if (!["open", "sot"].includes(String(s.open_door_of_time)))
      set("open_door_of_time", "sot", "the Door of Time opens outright or by the game's own Song of Time");
    if (!["open", "closed"].includes(String(s.open_kakariko))) set("open_kakariko", "closed", "Kakariko's gate is open or the game's own");
    if (!["remove", "vanilla"].includes(String(s.shuffle_ganon_bosskey)) && !caps.worldFlags)
      set("shuffle_ganon_bosskey", "vanilla", "Ganon's boss key is removed or stays the game's");
  }
  if (caps.bosses && s.shuffle_dungeon_rewards !== "vanilla") set("shuffle_dungeon_rewards", "reward", "dungeon rewards shuffle among the bosses only");
  for (const k of ["shuffle_smallkeys", "shuffle_bosskeys", "shuffle_map", "shuffle_compass"]) {
    if (!SUPPORTED_SMALLKEYS.includes(String(s[k])) && !(k.startsWith("shuffle_map") || k === "shuffle_compass" ? s[k] === "startwith" : false))
      set(k, "dungeon", `"${String(s[k])}" (regional) is not built: in their own dungeon`);
  }
  if (!caps.startingItems && (s.starting_inventory as string[]).length) set("starting_inventory", [], "starting items need items.grant");
  const ganon = String(s.shuffle_ganon_bosskey);
  if (!["remove", "vanilla", "dungeon", "keysanity", "any_dungeon", "overworld", "on_lacs", "stones", "medallions", "dungeons", "tokens", "hearts"].includes(ganon))
    set("shuffle_ganon_bosskey", "dungeon", `"${ganon}" is not built`);
  if (s.trials_random) set("trials_random", false, "random trials count: the count given is used");
  if (s.starting_age === "random" && !caps.startingAge) set("starting_age", "child", "a game starts as child");
  // (a random age in the game's mode: the few checks the game can change leave an adult start's dungeons unfillable
  //  too often; an adult start chosen outright is kept)
  if (s.starting_age === "random" && !caps.worldFlags) set("starting_age", "child", "a random age needs the world's state set too: child");
  return out;
}
