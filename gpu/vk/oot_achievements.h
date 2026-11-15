/* (longshot) The achievements (docs/achievements.md), shared by the game side (host/oot_achievements.c) and the menu
   (gpu/vk/vk_menu.cpp), so the two never disagree on the order or the names.

   OOT_ACHIEVEMENT(id, title, description, mode, item1, item2, item3): unlocked when Link holds all (OOT_ACH_ALL) or any
   (OOT_ACH_ANY) of the named pouch contents, which are gpu/vk/oot_cheat_items.h's names ("" for none). A name alone asks for
   one or more; "name>=N" asks for at least N of it (Gold Skulltula Tokens). "Bottles" is every bottle held. A "gd:" name
   is a GameData flag read by its name (host/oot_state_tap.c hos_oot_flag_number): a counter such as
   DefeatedEnemyNum.<enemy>, PlayerStatus.MaxLife in quarter hearts, or a Bool, true counting 1. A bag tier, and any item an upgrade may replace,
   is ANY of itself and the ones above it, since the game may drop the smaller one when it gives the bigger one.

   id is the key in the unlock file (user/achievements.txt): never change or reuse one. Titles and descriptions may change.
   Add new achievements at the end: the order is the menu's and rx_option_set's (OOT_ACHIEVEMENT_BASE + index). */
#ifndef OOT_ACHIEVEMENTS_H
#define OOT_ACHIEVEMENTS_H

#define OOT_ACH_ALL 0
#define OOT_ACH_ANY 1

#define OOT_ACHIEVEMENTS(X) \
    X("sword_and_shield", "Ready for Adventure", "Get the Kokiri Sword and the Deku Shield.", OOT_ACH_ALL, \
      "Weapon_Sword_Kokiri", "Weapon_Shield_Deku", "") \
    X("fairy_ocarina", "Fairy Ocarina", "Receive Saria's gift.", OOT_ACH_ALL, "Item_Ocarina_Fairy", "", "") \
    X("ocarina_of_time", "Ocarina of Time", "Receive the royal family's treasure.", OOT_ACH_ALL, "Item_Ocarina_Time", "", "") \
    X("stone_forest", "Kokiri's Emerald", "Free the Great Deku Tree from its curse.", OOT_ACH_ALL, "Item_Stone_Forest", "", "") \
    X("stone_fire", "Goron's Ruby", "Clear Dodongo's Cavern for the Gorons.", OOT_ACH_ALL, "Item_Stone_Fire", "", "") \
    X("stone_water", "Zora's Sapphire", "Rescue Princess Ruto from Lord Jabu-Jabu.", OOT_ACH_ALL, "Item_Stone_Water", "", "") \
    X("song_zelda", "Zelda's Lullaby", "Learn the royal family's song.", OOT_ACH_ALL, "Item_Melody_ZeldaLullaby", "", "") \
    X("song_epona", "Epona's Song", "Learn the song of Lon Lon Ranch.", OOT_ACH_ALL, "Item_Melody_EponaSong", "", "") \
    X("song_saria", "Saria's Song", "Learn Saria's song in the Sacred Forest Meadow.", OOT_ACH_ALL, "Item_Melody_SariaSong", "", "") \
    X("song_sun", "Sun's Song", "Learn the song that turns night to day.", OOT_ACH_ALL, "Item_Melody_SunSong", "", "") \
    X("song_time", "Song of Time", "Learn the song that moves the Blocks of Time.", OOT_ACH_ALL, "Item_Melody_TimeSong", "", "") \
    X("song_storms", "Song of Storms", "Learn the song from the windmill.", OOT_ACH_ALL, "Item_Melody_StormSong", "", "") \
    X("song_minuet", "Minuet of Forest", "Learn the warp song to the Sacred Forest Meadow.", OOT_ACH_ALL, "Item_Melody_ForestMinuet", "", "") \
    X("song_bolero", "Bolero of Fire", "Learn the warp song to Death Mountain Crater.", OOT_ACH_ALL, "Item_Melody_FireBolero", "", "") \
    X("song_serenade", "Serenade of Water", "Learn the warp song to Lake Hylia.", OOT_ACH_ALL, "Item_Melody_WaterSerenade", "", "") \
    X("song_nocturne", "Nocturne of Shadow", "Learn the warp song to the Graveyard.", OOT_ACH_ALL, "Item_Melody_ShadowNocturne", "", "") \
    X("song_requiem", "Requiem of Spirit", "Learn the warp song to the Desert Colossus.", OOT_ACH_ALL, "Item_Melody_SpiritRequiem", "", "") \
    X("song_prelude", "Prelude of Light", "Learn the warp song to the Temple of Time.", OOT_ACH_ALL, "Item_Melody_LightPrelude", "", "") \
    X("temple_forest", "Forest Temple", "Complete the Forest Temple and receive the Forest Medallion.", OOT_ACH_ALL, "Item_Medal_Forest", "", "") \
    X("temple_fire", "Fire Temple", "Complete the Fire Temple and receive the Fire Medallion.", OOT_ACH_ALL, "Item_Medal_Fire", "", "") \
    X("temple_water", "Water Temple", "Complete the Water Temple and receive the Water Medallion.", OOT_ACH_ALL, "Item_Medal_Water", "", "") \
    X("temple_shadow", "Shadow Temple", "Complete the Shadow Temple and receive the Shadow Medallion.", OOT_ACH_ALL, "Item_Medal_Shadow", "", "") \
    X("temple_spirit", "Spirit Temple", "Complete the Spirit Temple and receive the Spirit Medallion.", OOT_ACH_ALL, "Item_Medal_Spirit", "", "") \
    X("bomb_bag_big", "Big Bomb Bag", "Upgrade to the Big Bomb Bag.", OOT_ACH_ANY, "Item_BombBag_Medium", "Item_BombBag_Large", "") \
    X("bomb_bag_biggest", "Biggest Bomb Bag", "Upgrade to the Biggest Bomb Bag.", OOT_ACH_ANY, "Item_BombBag_Large", "", "") \
    X("quiver_big", "Big Quiver", "Upgrade to the Big Quiver.", OOT_ACH_ANY, "Item_Quiver_Medium", "Item_Quiver_Large", "") \
    X("quiver_biggest", "Biggest Quiver", "Upgrade to the Biggest Quiver.", OOT_ACH_ANY, "Item_Quiver_Large", "", "") \
    X("bullet_bag_big", "Big Bullet Bag", "Upgrade to the Big Bullet Bag.", OOT_ACH_ANY, "Item_BulletBag_Medium", "Item_BulletBag_Large", "") \
    X("bullet_bag_biggest", "Biggest Bullet Bag", "Upgrade to the Biggest Bullet Bag.", OOT_ACH_ANY, "Item_BulletBag_Large", "", "") \
    X("master_sword", "Blade of Evil's Bane", "Draw the Master Sword from its pedestal.", OOT_ACH_ALL, "Weapon_Sword_Master", "", "") \
    X("biggoron_sword", "A Blade That Won't Break", "Get Biggoron's Sword.", OOT_ACH_ALL, "Weapon_Sword_Biggoron", "", "") \
    X("mirror_shield", "Polished to a Shine", "Get the Mirror Shield.", OOT_ACH_ALL, "Weapon_Shield_Mirror", "", "") \
    X("goron_tunic", "Fireproof", "Get the Goron Tunic.", OOT_ACH_ALL, "Armor_Adult_Goron", "", "") \
    X("zora_tunic", "Gills Included", "Get the Zora Tunic.", OOT_ACH_ALL, "Armor_Adult_Zora", "", "") \
    X("iron_boots", "Heavy Footsteps", "Get the Iron Boots.", OOT_ACH_ALL, "Armor_Adult_HeavyBoot", "", "") \
    X("hover_boots", "Walking on Air", "Get the Hover Boots.", OOT_ACH_ALL, "Armor_Adult_HoverBoot", "", "") \
    X("hookshot", "Grappling Hook", "Get the Hookshot.", OOT_ACH_ANY, "Item_Hookshot", "Item_Longshot", "") \
    X("longshot", "Twice the Reach", "Upgrade the Hookshot to the Longshot.", OOT_ACH_ALL, "Item_Longshot", "", "") \
    X("megaton_hammer", "Hammer Time", "Get the Megaton Hammer.", OOT_ACH_ALL, "Item_Hammer", "", "") \
    X("lens_of_truth", "Eye for the Hidden", "Get the Lens of Truth.", OOT_ACH_ALL, "Item_GlassTruth", "", "") \
    X("goron_bracelet", "Strong Grip", "Get the Goron's Bracelet.", OOT_ACH_ANY, "Item_Gauntlet_Goron", "Armor_Adult_Gauntlet_Silver", \
      "Armor_Adult_Gauntlet_Gold") \
    X("silver_gauntlets", "Silver Strength", "Get the Silver Gauntlets.", OOT_ACH_ANY, "Armor_Adult_Gauntlet_Silver", \
      "Armor_Adult_Gauntlet_Gold", "") \
    X("golden_gauntlets", "Golden Strength", "Get the Golden Gauntlets.", OOT_ACH_ALL, "Armor_Adult_Gauntlet_Gold", "", "") \
    X("silver_scale", "Deep Diver", "Get the Silver Scale.", OOT_ACH_ANY, "Item_Scale_Silver", "Item_Scale_Gold", "") \
    X("golden_scale", "Deeper Diver", "Get the Golden Scale.", OOT_ACH_ALL, "Item_Scale_Gold", "", "") \
    X("gerudo_card", "Honorary Gerudo", "Earn the Gerudo's Card.", OOT_ACH_ALL, "Item_Token_Gerudo", "", "") \
    X("stone_of_agony", "Rumble in the Hand", "Get the Stone of Agony.", OOT_ACH_ALL, "Item_AgonyStone", "", "") \
    X("mask_of_truth", "Seeing Through Lies", "Get the Mask of Truth.", OOT_ACH_ALL, "Armor_Child_Mask_Truth", "", "") \
    X("bombchus", "Fuse on Wheels", "Get some Bombchus.", OOT_ACH_ALL, "Item_Bombchu", "", "") \
    X("magic_bean", "Plant It and See", "Get a Magic Bean.", OOT_ACH_ALL, "Item_MagicBean", "", "") \
    X("magic_meter", "A Spark of Magic", "Receive the power of magic.", OOT_ACH_ANY, "Item_FairyBless_MP", "Item_FairyBless_MPDouble", "") \
    X("double_magic", "Twice the Magic", "Double your magic.", OOT_ACH_ALL, "Item_FairyBless_MPDouble", "", "") \
    X("double_defense", "Tough as Stone", "Halve the damage you take.", OOT_ACH_ALL, "Item_FairyBless_DefenseDouble", "", "") \
    X("dins_fire", "Din's Fire", "Receive Din's Fire.", OOT_ACH_ALL, "Item_DinFire", "", "") \
    X("farores_wind", "Farore's Wind", "Receive Farore's Wind.", OOT_ACH_ALL, "Item_FaroreWind", "", "") \
    X("nayrus_love", "Nayru's Love", "Receive Nayru's Love.", OOT_ACH_ALL, "Item_NayruLove", "", "") \
    X("fire_arrow", "Flaming Arrows", "Get the Fire Arrow.", OOT_ACH_ALL, "Item_Arrow_Fire", "", "") \
    X("ice_arrow", "Frozen Arrows", "Get the Ice Arrow.", OOT_ACH_ALL, "Item_Arrow_Ice", "", "") \
    X("light_arrow", "Arrows of Light", "Get the Light Arrow.", OOT_ACH_ALL, "Item_Arrow_Light", "", "") \
    X("wallet_adult", "Deeper Pockets", "Upgrade to the Adult's Wallet.", OOT_ACH_ANY, "Item_Wallet_Medium", "Item_Wallet_Large", "") \
    X("wallet_giant", "Bottomless Pockets", "Upgrade to the Giant's Wallet.", OOT_ACH_ALL, "Item_Wallet_Large", "", "") \
    X("skulltula_10", "Spider Hunter", "Collect 10 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=10", "", "") \
    X("skulltula_20", "Spider Tracker", "Collect 20 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=20", "", "") \
    X("skulltula_30", "Spider Stalker", "Collect 30 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=30", "", "") \
    X("skulltula_40", "Spider Slayer", "Collect 40 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=40", "", "") \
    X("skulltula_50", "Spider Bane", "Collect 50 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=50", "", "") \
    X("skulltula_100", "Curse Lifted", "Collect all 100 Gold Skulltula Tokens.", OOT_ACH_ALL, "Item_Token_Gold>=100", "", "") \
    X("all_bottles", "Bottled Up", "Hold all five bottles.", OOT_ACH_ALL, "Bottles>=5", "", "") \
    X("boss_gohma", "Eye of the Storm", "Defeat Queen Gohma.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Gohma", "", "") \
    X("boss_dodongo", "Indigestion", "Defeat King Dodongo.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Dodongo", "", "") \
    X("boss_barinade", "Shocking Discovery", "Defeat Barinade.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Barinade", "", "") \
    X("boss_phantom_ganon", "Seeing Double", "Defeat Phantom Ganon.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_PhantomGanon", "", "") \
    X("boss_volvagia", "Dragon Slayer", "Defeat Volvagia.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Volvagia", "", "") \
    X("boss_morpha", "Water Under the Bridge", "Defeat Morpha.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Morpha", "", "") \
    X("boss_bongo_bongo", "Drum Solo", "Defeat Bongo Bongo.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_BongoBongo", "", "") \
    X("boss_twinrova", "Double Trouble Over", "Defeat Twinrova.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Twinrova", "", "") \
    X("boss_ganondorf", "King No More", "Defeat Ganondorf.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Ganondorf", "", "") \
    X("hero_of_time", "Hero of Time", "Defeat Ganon.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_DungeonBoss_Ganon", "", "") \
    X("hearts_10", "Big-Hearted", "Grow to ten hearts.", OOT_ACH_ALL, "gd:PlayerStatus.MaxLife>=40", "", "") \
    X("hearts_20", "Heart of a Hero", "Grow to all twenty hearts.", OOT_ACH_ALL, "gd:PlayerStatus.MaxLife>=80", "", "") \
    X("big_poes", "Ghost Buster", "Defeat ten Big Poes.", OOT_ACH_ALL, "gd:DefeatedEnemyNum.Enemy_Poe_Big>=10", "", "") \
    X("ride_epona", "Saddle Up", "Ride Epona.", OOT_ACH_ANY, "gd:GetEpona_IsRideEpona", "gd:Get_Epona_RidingEpona", "")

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
