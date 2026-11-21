// The shapes of the data tools/import_ootr.py writes (OoT Randomizer's tables, as data).

export interface RegionDef {
  name: string;
  scene?: string;
  hint?: string;
  alt_hint?: string;
  dungeon?: string;
  is_boss_room?: boolean;
  time_passes?: boolean;
  provides_time?: string;
  savewarp?: string;
  /** [location name, rule] */
  locations?: [string, string][];
  /** [event name, rule] */
  events?: [string, string][];
  /** [target region, rule] */
  exits?: [string, string][];
  /** the OoTR file it came from (Overworld, Deku Tree, Bosses...) */
  file: string;
}

/** [name, type (Chest, Song, NPC, GS Token...), vanilla item or null, categories] */
export type LocationDef = [string, string, string | null, string[]];

/** [name, type (Item, Song, SmallKey, Map...), progression (true, false or null: OoTR's), special fields] */
export type ItemDef = [string, string, boolean | null, Record<string, unknown> | null];

export interface SettingDef {
  name: string;
  kind: string;
  gui_text?: string;
  default?: unknown;
  minimum?: number;
  maximum?: number;
  /** [value, its title] */
  choices?: [string, string][];
}

/** [id, vague preposition, clear preposition, name, short name, colour, dungeon, shorter name] */
export type HintAreaDef = [string, string | null, string | null, string, string | null, string, string | null, string | null];

export interface HintDistDef {
  name: string;
  gui_name?: string;
  description?: string;
  add_locations?: { location: string; types: string[] }[];
  remove_locations?: { location: string; types: string[] }[];
  add_items?: { item: string; types: string[] }[];
  remove_items?: { item: string; types: string[] }[];
  dungeons_barren_limit?: number;
  dungeons_woth_limit?: number;
  one_hint_per_goal?: boolean;
  named_items_required?: boolean;
  vague_named_items?: boolean;
  distribution: Record<string, { order: number; weight: number; fixed: number; copies: number; remove_stones?: string[]; priority_stones?: string[] }>;
  [k: string]: unknown;
}
