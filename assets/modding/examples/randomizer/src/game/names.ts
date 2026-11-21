// OoT Randomizer's items by the game's own actor names: what a reward makes a chest drop and what items.grant gives.
//
// The names are the ones Longshot already holds (gpu/vk/oot_cheat_items.h, the Debug tab's inventory, and
// docs/dev/reference/items.md), not read from any game file. A progressive item is a list of tiers: the first one Link
// does not hold yet is the one given. What this table lacks (rupees, keys, maps, compasses...) the mod learns at run
// time: the drop a bound location's own placement names for its vanilla item (bind.ts), so the chest whose vanilla
// item is a blue rupee tells the mod what a blue rupee is called.

export const ITEM_ACTORS: Record<string, string[]> = {
  "Kokiri Sword": ["Weapon_Sword_Kokiri"],
  "Giants Knife": ["Weapon_Sword_Giant"],
  "Biggoron Sword": ["Weapon_Sword_Biggoron"],
  "Deku Shield": ["Weapon_Shield_Deku"],
  "Hylian Shield": ["Weapon_Shield_Hylian"],
  "Mirror Shield": ["Weapon_Shield_Mirror"],
  "Goron Tunic": ["Armor_Adult_Goron"],
  "Zora Tunic": ["Armor_Adult_Zora"],
  "Iron Boots": ["Armor_Adult_HeavyBoot"],
  "Hover Boots": ["Armor_Adult_HoverBoot"],
  "Bombchus (10)": ["Item_Bombchu"],
  "Bombchus (5)": ["Item_Bombchu"],
  "Bombchus (20)": ["Item_Bombchu"],
  "Bombchus": ["Item_Bombchu"],
  "Fire Arrows": ["Item_Arrow_Fire"],
  "Ice Arrows": ["Item_Arrow_Ice"],
  "Light Arrows": ["Item_Arrow_Light"],
  "Dins Fire": ["Item_DinFire"],
  "Farores Wind": ["Item_FaroreWind"],
  "Nayrus Love": ["Item_NayruLove"],
  "Boomerang": ["Item_Boomerang"],
  "Lens of Truth": ["Item_GlassTruth"],
  "Megaton Hammer": ["Item_Hammer"],
  "Magic Bean": ["Item_MagicBean"],
  "Bottle": ["Item_Bottle"],
  "Bottle with Milk": ["Item_Bottle"],
  "Stone of Agony": ["Item_AgonyStone"],
  "Gerudo Membership Card": ["Item_Token_Gerudo"],
  "Gold Skulltula Token": ["Item_Token_Gold"],
  "Piece of Heart": ["Obj_Heart_Piece"],
  "Heart Container": ["Obj_Heart_Container"],
  "Double Defense": ["Item_FairyBless_DefenseDouble"],
  "Keaton Mask": ["Item_Mask_Keaton"],
  "Skull Mask": ["Item_Mask_Skull"],
  "Spooky Mask": ["Item_Mask_Spooky"],
  "Bunny Hood": ["Item_Mask_Bunny"],
  "Goron Mask": ["Item_Mask_Goron"],
  "Zora Mask": ["Item_Mask_Zora"],
  "Gerudo Mask": ["Item_Mask_Gerudo"],
  "Mask of Truth": ["Item_Mask_Truth"],
  "Kokiri Emerald": ["Item_Stone_Forest"],
  "Goron Ruby": ["Item_Stone_Fire"],
  "Zora Sapphire": ["Item_Stone_Water"],
  "Forest Medallion": ["Item_Medal_Forest"],
  "Fire Medallion": ["Item_Medal_Fire"],
  "Water Medallion": ["Item_Medal_Water"],
  "Shadow Medallion": ["Item_Medal_Shadow"],
  "Spirit Medallion": ["Item_Medal_Spirit"],
  "Light Medallion": ["Item_Medal_Light"],
  "Zeldas Lullaby": ["Item_Melody_ZeldaLullaby"],
  "Eponas Song": ["Item_Melody_EponaSong"],
  "Sarias Song": ["Item_Melody_SariaSong"],
  "Suns Song": ["Item_Melody_SunSong"],
  "Song of Time": ["Item_Melody_TimeSong"],
  "Song of Storms": ["Item_Melody_StormSong"],
  "Minuet of Forest": ["Item_Melody_ForestMinuet"],
  "Bolero of Fire": ["Item_Melody_FireBolero"],
  "Serenade of Water": ["Item_Melody_WaterSerenade"],
  "Requiem of Spirit": ["Item_Melody_SpiritRequiem"],
  "Nocturne of Shadow": ["Item_Melody_ShadowNocturne"],
  "Prelude of Light": ["Item_Melody_LightPrelude"],
  "Bombs (5)": ["Item_Bomb"],
  "Bombs (10)": ["Item_Bomb"],
  "Bombs (20)": ["Item_Bomb"],
  "Deku Nuts (5)": ["Item_DekuNut"],
  "Deku Nuts (10)": ["Item_DekuNut"],
  "Deku Stick (1)": ["Item_DekuStick"],
  "Deku Seeds (30)": ["Item_DekuSeed"],
  "Arrows (5)": ["Item_Arrow_Normal"],
  "Arrows (10)": ["Item_Arrow_Normal"],
  "Arrows (30)": ["Item_Arrow_Normal"],
  // progressive: the tiers, in order
  "Progressive Hookshot": ["Item_Hookshot", "Item_Longshot"],
  "Progressive Strength Upgrade": ["Item_Gauntlet_Goron", "Armor_Adult_Gauntlet_Silver", "Armor_Adult_Gauntlet_Gold"],
  "Progressive Scale": ["Item_Scale_Silver", "Item_Scale_Gold"],
  "Progressive Wallet": ["Item_Wallet_Medium", "Item_Wallet_Large"],
  "Bomb Bag": ["Item_BombBag_Small", "Item_BombBag_Medium", "Item_BombBag_Large"],
  "Bow": ["Weapon_Range_Bow", "Item_Quiver_Medium", "Item_Quiver_Large"],
  "Slingshot": ["Weapon_Range_SlingShot", "Item_BulletBag_Medium", "Item_BulletBag_Large"],
  "Magic Meter": ["Item_FairyBless_MP", "Item_FairyBless_MPDouble"],
  "Ocarina": ["Item_Ocarina_Fairy", "Item_Ocarina_Time"],
};

/** The tier of an item to give when Link holds `held` of its family: null when he has every tier (or it has none) */
export function tierActor(item: string, heldTiers: number, learned?: Map<string, string>): string | null {
  const tiers = ITEM_ACTORS[item];
  if (tiers) return tiers[Math.min(heldTiers, tiers.length - 1)] ?? null;
  return learned?.get(item) ?? null;
}

/** Whether the item is one of several tiers (its reward follows what Link holds) */
export function progressive(item: string): boolean {
  return (ITEM_ACTORS[item]?.length ?? 0) > 1;
}

/** The kind of thing a drop is, from its actor's name or an item's: what binding a location to a placement compares.
 *  A name this cannot read is its own kind ("actor:<name>"), which binds only to the same name. */
export function dropClass(actor: string): string {
  const a = actor;
  if (/SmallKey|Key_?Small/i.test(a)) return "small_key";
  if (/BossKey|Key_?Boss/i.test(a)) return "boss_key";
  if (/Compass/i.test(a)) return "compass";
  if (/(^|_)(Dungeon)?Map(_|$)/i.test(a)) return "map";
  if (/Heart_?Piece/i.test(a)) return "heart_piece";
  if (/Heart_?Container/i.test(a)) return "heart_container";
  if (/Token_?Gold|GoldSkulltula/i.test(a)) return "token";
  const r = /Rupee_?(Green|Blue|Red|Purple|Huge|Gold|Silver)/i.exec(a);
  if (r) return "rupee:" + r[1].toLowerCase().replace("huge", "gold");
  if (/Heart/i.test(a)) return "recovery_heart";
  return "actor:" + a;
}

/** The kind of drop OoTR's vanilla item is (as dropClass reads the game's names) */
export function itemClass(item: string): string {
  if (/^Small Key/.test(item)) return "small_key";
  if (/^Boss Key/.test(item)) return "boss_key";
  if (/^Compass/.test(item)) return "compass";
  if (/^Map/.test(item)) return "map";
  if (item === "Piece of Heart" || item === "Piece of Heart (Treasure Chest Game)") return "heart_piece";
  if (item === "Heart Container") return "heart_container";
  if (item === "Gold Skulltula Token") return "token";
  const rupees: Record<string, string> = { "Rupee (1)": "green", "Rupees (5)": "blue", "Rupees (20)": "red", "Rupees (50)": "purple",
    "Rupees (200)": "gold" };
  if (rupees[item]) return "rupee:" + rupees[item];
  if (item === "Recovery Heart") return "recovery_heart";
  const a = ITEM_ACTORS[item];
  return a ? "actor:" + a[0] : "item:" + item;
}
