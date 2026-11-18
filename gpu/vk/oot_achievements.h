/* (longshot) The achievements (docs/achievements.md), shared by the game side (host/oot_achievements.c) and the menu
   (gpu/vk/vk_menu.cpp), so the two never disagree on the order or the names.

   OOT_ACHIEVEMENT(id, title, description, mode, item1, item2, item3): unlocked when Link holds all (OOT_ACH_ALL) or any
   (OOT_ACH_ANY) of the named pouch contents, which are gpu/vk/oot_cheat_items.h's names ("" for none). A name alone asks for
   one or more; "name>=N" asks for at least N of it (Gold Skulltula Tokens). "Bottles" is every bottle held, "Milk" the
   bottles of milk, "Songs" the songs learned (OOT_ACHIEVEMENT_SONGS). A "gd:" name is a GameData flag read by its name
   (host/oot_state_tap.c hos_oot_flag_number): a counter such as DefeatedEnemyNum.<enemy>, PlayerStatus.MaxLife in quarter
   hearts, or a Bool, true counting 1. A bag tier, and any item an upgrade may replace, is ANY of itself and the ones above
   it, since the game may drop the smaller one when it gives the bigger one.

   The set is the RetroAchievements base set for the N64 game, in its order, as far as these signals reach: each row is one
   of its achievements, with our own title, description and icon (docs/achievements.md lists the ones not tracked yet).

   id is the key in the unlock file (user/achievements.txt): never change or reuse one. Titles and descriptions may change.
   The order is the menu's and rx_option_set's (OOT_ACHIEVEMENT_BASE + index). */
#ifndef OOT_ACHIEVEMENTS_H
#define OOT_ACHIEVEMENTS_H

#define OOT_ACH_ALL 0
#define OOT_ACH_ANY 1

#define OOT_ACHIEVEMENTS(X) \
    X("stone_forest", "Kokiri's Emerald", "Free the Great Deku Tree from its curse.", OOT_ACH_ALL, "Item_Stone_Forest", "", "") \
    X("song_zelda", "An Audience with the Princess", "Meet Princess Zelda and learn the royal family's song.", OOT_ACH_ALL, \
      "Item_Melody_ZeldaLullaby", "", "") \
    X("goron_bracelet", "Strong Grip", "Cheer up Darunia and receive his gift.", OOT_ACH_ANY, \
      "Item_Gauntlet_Goron", "Armor_Adult_Gauntlet_Silver", "Armor_Adult_Gauntlet_Gold") \
    X("stone_fire", "Goron's Ruby", "Clear Dodongo's Cavern for the Gorons.", OOT_ACH_ALL, "Item_Stone_Fire", "", "") \
    X("stone_water", "Zora's Sapphire", "Rescue Princess Ruto from Lord Jabu-Jabu.", OOT_ACH_ALL, "Item_Stone_Water", "", "") \
    X("ocarina_of_time", "Ocarina of Time", "Catch the royal family's treasure as Zelda flees the castle.", OOT_ACH_ALL, \
      "Item_Ocarina_Time", "", "") \
    X("master_sword", "Blade of Evil's Bane", "Draw the Master Sword and wake seven years later.", OOT_ACH_ALL, \
      "Weapon_Sword_Master", "", "") \
    X("ride_epona", "Saddle Up", "Ride Epona across Hyrule Field.", OOT_ACH_ANY, \
      "gd:GetEpona_IsRideEpona", "gd:Get_Epona_RidingEpona", "") \
    X("temple_forest", "Forest Temple", "Complete the Forest Temple and receive the Forest Medallion.", OOT_ACH_ALL, \
      "Item_Medal_Forest", "", "") \
    X("temple_fire", "Fire Temple", "Complete the Fire Temple and receive the Fire Medallion.", OOT_ACH_ALL, \
      "Item_Medal_Fire", "", "") \
    X("iron_boots", "Heavy Footsteps", "Get the Iron Boots.", OOT_ACH_ALL, "Armor_Adult_HeavyBoot", "", "") \
    X("zora_tunic", "Gills Included", "Get the Zora Tunic.", OOT_ACH_ALL, "Armor_Adult_Zora", "", "") \
    X("temple_water", "Water Temple", "Complete the Water Temple and receive the Water Medallion.", OOT_ACH_ALL, \
      "Item_Medal_Water", "", "") \
    X("temple_shadow", "Shadow Temple", "Complete the Shadow Temple and receive the Shadow Medallion.", OOT_ACH_ALL, \
      "Item_Medal_Shadow", "", "") \
    X("gerudo_card", "Honorary Gerudo", "Earn the Gerudo's Card.", OOT_ACH_ALL, "Item_Token_Gerudo", "", "") \
    X("silver_gauntlets", "Silver Strength", "Find the Silver Gauntlets in the Spirit Temple.", OOT_ACH_ANY, \
      "Armor_Adult_Gauntlet_Silver", "Armor_Adult_Gauntlet_Gold", "") \
    X("temple_spirit", "Spirit Temple", "Complete the Spirit Temple and receive the Spirit Medallion.", OOT_ACH_ALL, \
      "Item_Medal_Spirit", "", "") \
    X("light_arrow", "Arrows of Light", "Meet Princess Zelda once more and receive the Light Arrow.", OOT_ACH_ALL, \
      "Item_Arrow_Light", "", "") \
    X("ganon", "The Evil King Sealed", "Defeat Ganon.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Ganon", "", "") \
    X("bullet_bag_big", "Big Bullet Bag", "Win your first Bullet Bag upgrade at a target range.", OOT_ACH_ANY, \
      "Item_BulletBag_Medium", "Item_BulletBag_Large", "") \
    X("milk", "Fresh from the Farm", "Fill a bottle with milk.", OOT_ACH_ALL, "Milk", "", "") \
    X("bullet_bag_biggest", "Biggest Bullet Bag", "Win your second Bullet Bag upgrade at a target range.", OOT_ACH_ANY, \
      "Item_BulletBag_Large", "", "") \
    X("bomb_bag_big", "Big Bomb Bag", "Win your first Bomb Bag upgrade.", OOT_ACH_ANY, \
      "Item_BombBag_Medium", "Item_BombBag_Large", "") \
    X("bomb_bag_biggest", "Biggest Bomb Bag", "Win your second Bomb Bag upgrade.", OOT_ACH_ANY, "Item_BombBag_Large", "", "") \
    X("bombchus", "Fuse on Wheels", "Get some Bombchus.", OOT_ACH_ALL, "Item_Bombchu", "", "") \
    X("dins_fire", "Din's Fire", "Receive Din's Fire.", OOT_ACH_ALL, "Item_DinFire", "", "") \
    X("magic_bean", "Plant It and See", "Get a Magic Bean.", OOT_ACH_ALL, "Item_MagicBean", "", "") \
    X("silver_scale", "Deep Diver", "Win the Silver Scale in Zora's Domain.", OOT_ACH_ANY, \
      "Item_Scale_Silver", "Item_Scale_Gold", "") \
    X("farores_wind", "Farore's Wind", "Receive Farore's Wind.", OOT_ACH_ALL, "Item_FaroreWind", "", "") \
    X("mask_of_truth", "Seeing Through Lies", "Finish the mask shop's errands and earn the Mask of Truth.", OOT_ACH_ALL, \
      "Armor_Child_Mask_Truth", "", "") \
    X("hookshot", "Grappling Hook", "Get the Hookshot.", OOT_ACH_ANY, "Item_Hookshot", "Item_Longshot", "") \
    X("big_poes", "Ghost Buster", "Defeat ten Big Poes.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_Poe_Big>=10", "", "") \
    X("all_bottles", "Bottled Up", "Hold all five bottles.", OOT_ACH_ALL, "Bottles>=5", "", "") \
    X("quiver_big", "Big Quiver", "Win your first quiver upgrade.", OOT_ACH_ANY, "Item_Quiver_Medium", "Item_Quiver_Large", "") \
    X("goron_tunic", "Fireproof", "Get the Goron Tunic.", OOT_ACH_ALL, "Armor_Adult_Goron", "", "") \
    X("fire_arrow", "Flaming Arrows", "Get the Fire Arrow.", OOT_ACH_ALL, "Item_Arrow_Fire", "", "") \
    X("lens_of_truth", "Eye for the Hidden", "Get the Lens of Truth.", OOT_ACH_ALL, "Item_GlassTruth", "", "") \
    X("biggoron_sword", "A Blade That Won't Break", "Get Biggoron's Sword.", OOT_ACH_ALL, "Weapon_Sword_Biggoron", "", "") \
    X("quiver_biggest", "Biggest Quiver", "Win your second quiver upgrade.", OOT_ACH_ANY, "Item_Quiver_Large", "", "") \
    X("ice_arrow", "Frozen Arrows", "Clear the Gerudo Training Ground and claim its prize.", OOT_ACH_ALL, \
      "Item_Arrow_Ice", "", "") \
    X("nayrus_love", "Crystal Barrier", "Receive Nayru's Love.", OOT_ACH_ALL, "Item_NayruLove", "", "") \
    X("all_songs", "Maestro", "Learn all twelve songs.", OOT_ACH_ALL, "Songs>=12", "", "") \
    X("hearts_20", "Heart of a Hero", "Grow to all twenty hearts.", OOT_ACH_ALL, "gd:PlayerStatus.MaxLife>=80", "", "") \
    X("double_defense", "Tough as Stone", "Halve the damage you take.", OOT_ACH_ALL, "Item_FairyBless_DefenseDouble", "", "") \
    X("skulltula_10", "Spider Hunter", "Collect 10 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=10", "", "") \
    X("skulltula_20", "Spider Tracker", "Collect 20 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=20", "", "") \
    X("skulltula_30", "Spider Stalker", "Collect 30 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=30", "", "") \
    X("skulltula_40", "Spider Slayer", "Collect 40 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=40", "", "") \
    X("skulltula_50", "Spider Bane", "Collect 50 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=50", "", "") \
    X("skulltula_100", "Curse Lifted", "Collect all 100 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=100", "", "") \
    X("golden_scale", "Deeper Diver", "Land a big fish as an adult and win the Golden Scale.", OOT_ACH_ALL, \
      "Item_Scale_Gold", "", "")

/* "Songs" (host/oot_achievements.c ach_holds): how many of these the Inventory page's counts hold */
#define OOT_ACHIEVEMENT_SONGS \
    "Item_Melody_ZeldaLullaby", "Item_Melody_EponaSong", "Item_Melody_SariaSong", "Item_Melody_SunSong", "Item_Melody_TimeSong", \
    "Item_Melody_StormSong", "Item_Melody_ForestMinuet", "Item_Melody_FireBolero", "Item_Melody_WaterSerenade", \
    "Item_Melody_ShadowNocturne", "Item_Melody_SpiritRequiem", "Item_Melody_LightPrelude"

/* "Bottles" (host/hos_main.c oot_inventory_refresh): the sum of these pouch items' counts, each kind of bottle being one */
#define OOT_ACHIEVEMENT_BOTTLES \
    "Item_Bottle", "Item_Bottle_RedPotion", "Item_Bottle_GreenPotion", "Item_Bottle_BluePotion", "Item_Bottle_BlueFire", \
    "Item_Bottle_Fish", "Item_Bottle_Letter", "Item_Bottle_BigPoe", "Item_Bottle_Poe", "Item_Bottle_Bug", "Item_Bottle_Fairy", \
    "Item_Bottle_Milk", "Item_Bottle_HalfMilk"

/* rx_option_set ids from the game side: OOT_ACHIEVEMENT_BASE + index is 1 once that achievement is unlocked (the unlock file's,
   sent once at the start, then each new one); OOT_ACHIEVEMENT_TOAST_ID with an index asks for its pop-up. Past the Inventory
   page's OOT_CHEAT_ITEM_BASE + its items. */
#define OOT_ACHIEVEMENT_TOAST_ID 8191
#define OOT_ACHIEVEMENT_BASE 8192
/* rx_option_set(OOT_ACHIEVEMENTS_PAUSED_ID, 1) from the game side once a debug tool has been used in this run (host/oot_achievements.c
   hos_oot_achievements_cheated): none unlock until the game starts again, and the Achievements page says why. The game side
   decides this itself, from the cheat actions it runs: no option of vk_api.h, which stamps the shader caches. */
#define OOT_ACHIEVEMENTS_PAUSED_ID 8190

#endif
