// The seed's world in the game: the dungeons' items by the game's names (items.grant takes Item_Dungeon_<kind>_<dungeon>,
// the game's DungeonInfo flags), and the parts of the world's state a seed's settings open (world.setState's names).
// Names only, as the API's docs give them: no table of the game's data.
import type { Seed } from "../engine/index.js";

/** OoTR's dungeon names to the game's (DungeonInfo.<dungeon>: docs/dev/reference/items.md) */
const DUNGEON: Record<string, string> = {
  "Deku Tree": "InsideTheDekuTree", "Dodongos Cavern": "DodongoCavern", "Jabu Jabus Belly": "InsideJabuJabuBelly",
  "Forest Temple": "ForestTemple", "Fire Temple": "FireTemple", "Water Temple": "WaterTemple",
  "Shadow Temple": "ShadowTemple", "Spirit Temple": "SpiritTemple", "Bottom of the Well": "BottomOfTheWell",
  "Ice Cavern": "IceCavern", "Gerudo Training Ground": "GerudoTrainingGround", "Ganons Castle": "InsideGanonCastle",
  "Thieves Hideout": "GerudoFortress",
};
const KIND: Record<string, string> = { "Small Key": "SmallKey", "Boss Key": "BossKey", "Map": "Map", "Compass": "Compass" };

/** "Small Key (Forest Temple)" -> "Item_Dungeon_SmallKey_ForestTemple"; null for anything else */
export function dungeonActor(item: string): string | null {
  const m = /^(Small Key|Boss Key|Map|Compass) \((.+)\)$/.exec(item);
  const d = m ? DUNGEON[m[2]] : undefined;
  return m && d ? `Item_Dungeon_${KIND[m[1]]}_${d}` : null;
}

/** The world's states a seed turns on at a new playthrough (world.setState), by its settings */
export function worldStates(seed: Seed): string[] {
  const s = seed.settings;
  const on: string[] = [];
  if (s.open_forest === "open" || s.open_forest === "closed_deku") on.push("openForest");
  if (s.open_door_of_time === "open") on.push("openDoorOfTime");
  if (s.open_kakariko === "open") on.push("kakarikoGate");
  const trials = ["Forest", "Fire", "Water", "Shadow", "Spirit", "Light"];
  for (const t of trials) if (!seed.activeTrials.includes(t)) on.push(`trial${t}`);
  if (!seed.activeTrials.length) on.push("trialsCleared");
  return on;
}
