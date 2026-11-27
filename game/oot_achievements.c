/* OoT-specific achievement catalog and live evaluator (game/oot_achievements.h). */
#include "oot_achievements.h"
#include "achievements.h"
#include "flags.h"
#include "game.h"
#include "game_host.h"
#include "oot_heart_containers.h"
#include <stdio.h>
#include <string.h>

static const AchievementDef oot_defs[] = {
    /* Story */
    {"hero_begins", "Hero's Beginning", "Obtain the Kokiri Sword and Deku Shield.", GAME_ACH_STORY, 10, 0, 1},
    {"stone_emerald", "Child of the Forest", "Obtain the Kokiri's Emerald.", GAME_ACH_STORY, 15, 0, 1},
    {"stone_ruby", "Brother of the Gorons", "Obtain the Goron's Ruby.", GAME_ACH_STORY, 15, 0, 1},
    {"stone_sapphire", "Zora's Engagement", "Obtain Zora's Sapphire.", GAME_ACH_STORY, 15, 0, 1},
    {"story_epona_song", "Song of the Ranch", "Learn Epona's Song from Malon at Lon Lon Ranch.", GAME_ACH_STORY, 15, 0, 1},
    {"story_ocarina_time", "Keeper of Time", "Receive the Ocarina of Time from Princess Zelda.", GAME_ACH_STORY, 20, 0, 1},
    {"hero_of_time", "Hero of Time", "Draw the Master Sword and awaken as an Adult.", GAME_ACH_STORY, 25, 0, 1},
    {"all_medallions", "Awakened Sages", "Awaken all six Sages and collect every Medallion.", GAME_ACH_STORY, 50, 0, 6},
    {"castle_escape", "Race Against Time", "Escape from the collapsing Ganon's Castle.", GAME_ACH_STORY, 25, 1, 1},
    {"legend_complete", "Legend of Hyrule", "Complete Ocarina of Time and reach the ending.", GAME_ACH_STORY, 100, 1, 1},
    /* Dungeons & Bosses */
    {"boss_gohma", "Parasitic Armored Arachnid", "Defeat Queen Gohma in Inside the Deku Tree.", GAME_ACH_DUNGEONS, 15, 0, 1},
    {"boss_dodongo", "Infernal Dinosaur", "Defeat King Dodongo in Dodongo's Cavern.", GAME_ACH_DUNGEONS, 15, 0, 1},
    {"boss_barinade", "Bio-Electric Anemone", "Defeat Barinade in Inside Jabu-Jabu's Belly.", GAME_ACH_DUNGEONS, 15, 0, 1},
    {"boss_phantom_ganon", "Evil Spirit from Beyond", "Defeat Phantom Ganon in the Forest Temple.", GAME_ACH_DUNGEONS, 20, 0, 1},
    {"boss_volvagia", "Subterranean Lava Dragon", "Defeat Volvagia in the Fire Temple.", GAME_ACH_DUNGEONS, 20, 0, 1},
    {"boss_morpha", "Giant Aquatic Amoeba", "Defeat Morpha in the Water Temple.", GAME_ACH_DUNGEONS, 20, 0, 1},
    {"boss_bongo_bongo", "Phantom Shadow Beast", "Defeat Bongo Bongo in the Shadow Temple.", GAME_ACH_DUNGEONS, 20, 0, 1},
    {"boss_twinrova", "Sorceress Sisters", "Defeat Twinrova in the Spirit Temple.", GAME_ACH_DUNGEONS, 20, 0, 1},
    {"boss_all", "Conqueror of Temples", "Claim all eight dungeon Boss Heart Containers.", GAME_ACH_DUNGEONS, 50, 0, 8},
    /* Collectibles */
    {"skulltulas_10", "Spider Spotter", "Collect 10 Gold Skulltula Tokens.", GAME_ACH_COLLECTIBLES, 10, 0, 10},
    {"skulltulas_50", "Curse Breaker", "Collect 50 Gold Skulltula Tokens.", GAME_ACH_COLLECTIBLES, 25, 0, 50},
    {"skulltulas_100", "Master of the House", "Collect all 100 Gold Skulltula Tokens.", GAME_ACH_COLLECTIBLES, 75, 0, 100},
    {"heart_piece_first", "A Piece of Heart", "Find your first Piece of Heart.", GAME_ACH_COLLECTIBLES, 10, 0, 1},
    {"hearts_max", "Full of Heart", "Reach 20 Heart Containers.", GAME_ACH_COLLECTIBLES, 50, 0, 20},
    {"bottles_all", "Bottled Up", "Obtain 4 Empty Bottles.", GAME_ACH_COLLECTIBLES, 25, 0, 4},
    {"wallet_giant", "Hyrule's Wealthiest", "Obtain the Giant's Wallet or hold 500 Rupees.", GAME_ACH_COLLECTIBLES, 20, 0, 1},
    {"stone_of_agony", "Secret Seeker", "Obtain the Stone of Agony from the House of Skulltula.", GAME_ACH_COLLECTIBLES, 15, 0, 1},
    /* Equipment & Songs */
    {"songs_all", "Master Musician", "Learn all 12 Ocarina songs.", GAME_ACH_EQUIPMENT, 35, 0, 12},
    {"mask_truth", "Seeker of Truth", "Obtain the Mask of Truth.", GAME_ACH_EQUIPMENT, 25, 0, 1},
    {"eye_of_truth", "Eye of Truth", "Obtain the Lens of Truth from the Bottom of the Well.", GAME_ACH_EQUIPMENT, 20, 0, 1},
    {"megaton_hammer", "Hammer Time", "Claim the Megaton Hammer in the Fire Temple.", GAME_ACH_EQUIPMENT, 15, 0, 1},
    {"longshot_master", "Longshot", "Upgrade the Hookshot to the Longshot in the Water Temple.", GAME_ACH_EQUIPMENT, 20, 0, 1},
    {"golden_strength", "Titan's Strength", "Obtain the Golden Gauntlets inside Ganon's Castle.", GAME_ACH_EQUIPMENT, 25, 0, 1},
    {"goddess_magic", "Blessing of the Three", "Obtain Din's Fire, Farore's Wind, and Nayru's Love.", GAME_ACH_EQUIPMENT, 30, 0, 3},
    {"elemental_arrows", "Elemental Archer", "Obtain the Fire, Ice, and Light Arrows.", GAME_ACH_EQUIPMENT, 35, 0, 3},
    {"sword_biggoron", "Legendary Blade", "Obtain the unbroken Biggoron's Sword.", GAME_ACH_EQUIPMENT, 35, 0, 1},
    {"magic_double", "Great Fairy's Blessing", "Obtain Double Magic and Double Defense.", GAME_ACH_EQUIPMENT, 25, 0, 1},
    {"full_arsenal", "Fully Geared", "Obtain both Tunics, both Boots, and the Mirror Shield.", GAME_ACH_EQUIPMENT, 30, 0, 1},
    {"explorer", "Hyrule Cartographer", "Visit 15 major regions across Hyrule.", GAME_ACH_EQUIPMENT, 25, 0, 15},
    /* Mini-Games */
    {"minigame_diving", "Pearl Diver", "Win the Zora's Domain diving game and earn the Silver Scale.", GAME_ACH_MINIGAMES, 15, 0, 1},
    {"minigame_fishing", "Master Angler", "Catch a record fish at the Fishing Pond and earn the Golden Scale.", GAME_ACH_MINIGAMES, 25, 0, 1},
    {"minigame_target", "Forest Marksman", "Hit the Lost Woods target and earn the Biggest Bullet Bag.", GAME_ACH_MINIGAMES, 15, 0, 1},
    {"minigame_shooting", "Bullseye", "Win a Shooting Gallery challenge for an upgraded Bullet Bag or Quiver.", GAME_ACH_MINIGAMES, 20, 0, 1},
    {"minigame_bowling", "Strike!", "Win the Bombchu Bowling Alley prize and obtain the Biggest Bomb Bag.", GAME_ACH_MINIGAMES, 20, 0, 1},
    {"minigame_archery", "Sharpshooter", "Score 1,500 points in Horseback Archery and earn the Biggest Quiver.", GAME_ACH_MINIGAMES, 30, 0, 1},
    {"minigame_dampe", "Gravekeeper's Sprint", "Win Dampe's graveyard race and claim the Hookshot.", GAME_ACH_MINIGAMES, 15, 0, 1},
    {"minigame_gerudo_card", "Honorary Gerudo", "Rescue all four carpenters and earn the Gerudo's Card.", GAME_ACH_MINIGAMES, 20, 0, 1},
    {"minigame_gtg", "Trial of the Gerudo", "Complete the Gerudo Training Ground and claim the Ice Arrows.", GAME_ACH_MINIGAMES, 35, 0, 1},
    /* Challenges */
    {"challenge_three_hearts", "Minimalist Hero", "Claim a Boss Heart Container with only 3 max hearts.", GAME_ACH_CHALLENGES, 50, 0, 1},
    {"challenge_untouchable", "Untouchable", "Claim a Boss Heart Container without taking damage in the boss room.", GAME_ACH_CHALLENGES, 50, 0, 1},
};

static volatile int ach_tainted;
static volatile int ach_inited;
static volatile uint32_t ach_reset_gen;

void game_achievements_init(void) {
    if (__atomic_exchange_n(&ach_inited, 1, __ATOMIC_ACQ_REL)) return;
    achievements_register(oot_defs, (int)(sizeof oot_defs / sizeof oot_defs[0]));
    achievements_load(hos_achievements_file());
}

int game_achievements_reset(void) {
    if (!__atomic_load_n(&ach_inited, __ATOMIC_ACQUIRE)) game_achievements_init();
    __atomic_add_fetch(&ach_reset_gen, 1, __ATOMIC_ACQ_REL);
    return achievements_clear_and_save();
}

void oot_achievements_mark_tainted(void) {
    __atomic_store_n(&ach_tainted, 1, __ATOMIC_RELEASE);
}

static int compute_pause_reason(void) {
    if (rx_option(HOS_OPT_CHEAT_HEARTS, 0) > 0 || rx_option(HOS_OPT_CHEAT_FLIGHT, 0) > 0 ||
        rx_option(HOS_OPT_CHEAT_CAMERA, 0) > 0 || rx_option(HOS_OPT_CHEAT_SPEED, 100) != 100 ||
        hos_cheats_any_active())
        return GAME_ACH_PAUSED_CHEAT_ACTIVE;
    if (__atomic_load_n(&ach_tainted, __ATOMIC_ACQUIRE)) return GAME_ACH_PAUSED_SESSION_TAINTED;
    return GAME_ACH_ACTIVE;
}

static const char *const REGION_PREFIXES[] = {
    "KokiriForest", "LostWood", "SacredForestMeadow", "HyruleField", "Market", "HyruleCastle", "GanonCastle",
    "KakarikoVillage", "Graveyard", "DeathMountainTrail", "DeathMountainCrater", "GoronCity", "ZoraRiver",
    "ZoraDomain", "ZoraFountain", "GerudoValley", "GerudoFortress", "HountedWasteland", "DesertColossus"
};
static const char *const BOSS_ROOMS[HEART_CONTAINERS] = {
    "GohmaStage", "DodongoStage", "BarinadeStage", "PhantomGanonStage",
    "VolvagiaStage", "MorphaStage", "BongoBongoStage", "TwinrovaStage"
};
static const char *const BOSS_IDS[HEART_CONTAINERS] = {
    "boss_gohma", "boss_dodongo", "boss_barinade", "boss_phantom_ganon",
    "boss_volvagia", "boss_morpha", "boss_bongo_bongo", "boss_twinrova"
};
static const char *const MEDALLIONS[6] = {
    "Item_Medal_Forest", "Item_Medal_Fire", "Item_Medal_Water",
    "Item_Medal_Shadow", "Item_Medal_Spirit", "Item_Medal_Light"
};
static const char *const SONGS[12] = {
    "Item_Melody_ZeldaLullaby", "Item_Melody_EponaSong", "Item_Melody_SariaSong", "Item_Melody_SunSong",
    "Item_Melody_TimeSong", "Item_Melody_StormSong", "Item_Melody_ForestMinuet", "Item_Melody_FireBolero",
    "Item_Melody_WaterSerenade", "Item_Melody_ShadowNocturne", "Item_Melody_SpiritRequiem", "Item_Melody_LightPrelude"
};

static int has_item(Ctx *c, const char *name) { return oot_tools_item_count(c, name) > 0; }

static void eval_exploration(const char *map, int reset_visited) {
    static uint32_t visited_mask;
    if (reset_visited) visited_mask = 0;
    if (!map[0]) return;
    for (unsigned i = 0; i < (unsigned)(sizeof REGION_PREFIXES / sizeof REGION_PREFIXES[0]); i++) {
        const size_t n = strlen(REGION_PREFIXES[i]);
        if (!strncmp(map, REGION_PREFIXES[i], n) && (map[n] == 0 || map[n] == '_')) {
            visited_mask |= 1u << i;
            break;
        }
    }
    int count = 0;
    for (unsigned i = 0; i < (unsigned)(sizeof REGION_PREFIXES / sizeof REGION_PREFIXES[0]); i++)
        if (visited_mask & (1u << i)) count++;
    achievements_set_progress("explorer", count);
    if (!strncmp(map, "CrumblingGanonCastle", 20)) achievements_unlock("castle_escape");
    if (!strncmp(map, "Demo_ShootingLocation_Tapestry_ED", 33)) achievements_unlock("legend_complete");
}

void oot_achievements_tick(Ctx *c, uint64_t actor) {
    (void)actor;
    if (!__atomic_load_n(&ach_inited, __ATOMIC_ACQUIRE)) game_achievements_init();

    const int64_t now = hos_now_ns();
    static int64_t last_tick_ns;
    /* Clear session taint if Link was inactive (title/file select/save reload gap > 5s). */
    if (last_tick_ns && now - last_tick_ns > 5000000000LL) __atomic_store_n(&ach_tainted, 0, __ATOMIC_RELEASE);
    last_tick_ns = now;

    const int paused = compute_pause_reason();
    achievements_set_paused(paused);
    if (paused != GAME_ACH_ACTIVE) return;

    const uint64_t mgr = game_flags_mgr();
    if (!mgr) return;

    int loading = 0;
    if (game_flag_bool(mgr, 0xef2b60c2u, &loading) && loading) return;   /* Sequence_IsLoadingBanc */

    static int prev_life = -1;
    static int boss_room_idx = -1, boss_room_damaged = 0, prev_boss_mask = -1;
    static char cur_map[80];
    static int64_t next_scan_ns;
    static uint32_t seen_reset_gen;
    int reset_visited = 0;
    const uint32_t cur_reset_gen = __atomic_load_n(&ach_reset_gen, __ATOMIC_ACQUIRE);
    if (cur_reset_gen != seen_reset_gen) {
        seen_reset_gen = cur_reset_gen;
        prev_life = -1;
        boss_room_idx = -1;
        boss_room_damaged = 0;
        prev_boss_mask = -1;
        next_scan_ns = 0;
        reset_visited = 1;
    }

    int64_t life = -1, max_life = -1;
    game_flag_number(mgr, GAME_FLAG_INT, 0x31ab5580u, &life);       /* PlayerStatus.Life */
    game_flag_number(mgr, GAME_FLAG_INT, 0xfbe01da1u, &max_life);   /* PlayerStatus.MaxLife */
    if (boss_room_idx >= 0 && prev_life >= 0 && life >= 0 && life < prev_life) boss_room_damaged = 1;
    if (life >= 0) prev_life = (int)life;

    /* Throttled full scan every 0.5s (30 frames at 60 fps) */
    if (now < next_scan_ns) return;
    next_scan_ns = now + 500000000LL;

    hos_oot_heart_containers_load();
    if (!game_flag_text(mgr, 0x1d6189dau, cur_map, sizeof cur_map)) cur_map[0] = 0;
    eval_exploration(cur_map, reset_visited);

    /* Track active boss room for no-hit challenge */
    int in_boss = -1;
    for (int i = 0; i < HEART_CONTAINERS; i++) {
        const size_t n = strlen(BOSS_ROOMS[i]);
        if (!strncmp(cur_map, BOSS_ROOMS[i], n) && (cur_map[n] == 0 || cur_map[n] == '_')) { in_boss = i; break; }
    }
    if (in_boss != boss_room_idx) {
        boss_room_idx = in_boss;
        boss_room_damaged = 0;
    }

    /* Boss Heart Containers -> individual boss unlocks + 3-heart & untouchable challenges */
    const int boss_mask = hos_oot_heart_containers_mask();
    if (boss_mask >= 0) {
        int taken = 0;
        for (int i = 0; i < HEART_CONTAINERS; i++) {
            if (boss_mask & (1 << i)) {
                taken++;
                achievements_unlock(BOSS_IDS[i]);
            }
        }
        achievements_set_progress("boss_all", taken);
        if (prev_boss_mask >= 0) {
            const int gained = boss_mask & ~prev_boss_mask;
            if (gained) {
                if (max_life == 12) achievements_unlock("challenge_three_hearts");
                if (boss_room_idx >= 0 && (gained & (1 << boss_room_idx)) && !boss_room_damaged)
                    achievements_unlock("challenge_untouchable");
            }
        }
        prev_boss_mask = boss_mask;
    }

    /* Story & Equipment */
    if (has_item(c, "Weapon_Sword_Kokiri") && has_item(c, "Weapon_Shield_Deku")) achievements_unlock("hero_begins");
    if (has_item(c, "Item_Stone_Forest")) achievements_unlock("stone_emerald");
    if (has_item(c, "Item_Stone_Fire")) achievements_unlock("stone_ruby");
    if (has_item(c, "Item_Stone_Water")) achievements_unlock("stone_sapphire");
    if (has_item(c, "Item_Melody_EponaSong")) achievements_unlock("story_epona_song");
    if (has_item(c, "Item_Ocarina_Time")) achievements_unlock("story_ocarina_time");

    int child = 1;
    if (game_flag_bool(mgr, 0xcea220d3u, &child) && !child && has_item(c, "Weapon_Sword_Master"))
        achievements_unlock("hero_of_time");

    int medals = 0;
    for (int i = 0; i < 6; i++)
        if (has_item(c, MEDALLIONS[i])) medals++;
    achievements_set_progress("all_medallions", medals);

    int songs = 0;
    for (int i = 0; i < 12; i++)
        if (has_item(c, SONGS[i])) songs++;
    achievements_set_progress("songs_all", songs);

    if (has_item(c, "Armor_Child_Mask_Truth")) achievements_unlock("mask_truth");
    if (has_item(c, "Item_AgonyStone")) achievements_unlock("stone_of_agony");
    if (has_item(c, "Item_GlassTruth")) achievements_unlock("eye_of_truth");
    if (has_item(c, "Item_Hammer")) achievements_unlock("megaton_hammer");
    if (has_item(c, "Item_Longshot")) achievements_unlock("longshot_master");
    if (has_item(c, "Armor_Adult_Gauntlet_Gold")) achievements_unlock("golden_strength");
    {
        const int spells = (has_item(c, "Item_DinFire") ? 1 : 0) + (has_item(c, "Item_FaroreWind") ? 1 : 0) +
                           (has_item(c, "Item_NayruLove") ? 1 : 0);
        if (spells > 0) achievements_set_progress("goddess_magic", spells);
        const int arrows = (has_item(c, "Item_Arrow_Fire") ? 1 : 0) + (has_item(c, "Item_Arrow_Ice") ? 1 : 0) +
                           (has_item(c, "Item_Arrow_Light") ? 1 : 0);
        if (arrows > 0) achievements_set_progress("elemental_arrows", arrows);
    }
    if (has_item(c, "Weapon_Sword_Biggoron")) achievements_unlock("sword_biggoron");
    if (has_item(c, "Item_FairyBless_MPDouble") && has_item(c, "Item_FairyBless_DefenseDouble"))
        achievements_unlock("magic_double");
    if (has_item(c, "Armor_Adult_Goron") && has_item(c, "Armor_Adult_Zora") &&
        has_item(c, "Armor_Adult_HeavyBoot") && has_item(c, "Armor_Adult_HoverBoot") &&
        has_item(c, "Weapon_Shield_Mirror"))
        achievements_unlock("full_arsenal");

    /* Collectibles */
    const int tokens = oot_tools_pouch_count(c, "Item_Token_Gold");
    if (tokens > 0) {
        achievements_set_progress("skulltulas_10", tokens);
        achievements_set_progress("skulltulas_50", tokens);
        achievements_set_progress("skulltulas_100", tokens);
    }
    const int held_hp = oot_tools_pouch_count(c, "Obj_Heart_Piece");
    const int total_hp = heart_pieces_total((int)max_life, hos_oot_heart_containers_taken(), held_hp);
    if (total_hp >= 1) achievements_unlock("heart_piece_first");
    if (max_life >= 12) achievements_set_progress("hearts_max", (int)(max_life / 4));

    const int bottles = oot_tools_pouch_count(c, "Item_Bottle");
    if (bottles > 0) achievements_set_progress("bottles_all", bottles);

    int64_t rupees = 0;
    game_flag_number(mgr, GAME_FLAG_INT, 0xa77921d7u, &rupees);   /* PlayerStatus.CurrentRupee */
    if (has_item(c, "Item_Wallet_Large") || rupees >= 500) achievements_unlock("wallet_giant");

    /* Mini-Games (defensive upgrade checks so higher-tier upgrades still credit earlier tiers) */
    if (has_item(c, "Item_Scale_Silver") || has_item(c, "Item_Scale_Gold")) achievements_unlock("minigame_diving");
    if (has_item(c, "Item_Scale_Gold")) achievements_unlock("minigame_fishing");
    if (has_item(c, "Item_BulletBag_Large")) achievements_unlock("minigame_target");
    if (has_item(c, "Item_BulletBag_Medium") || has_item(c, "Item_BulletBag_Large") ||
        has_item(c, "Item_Quiver_Medium") || has_item(c, "Item_Quiver_Large"))
        achievements_unlock("minigame_shooting");
    if (has_item(c, "Item_BombBag_Large")) achievements_unlock("minigame_bowling");
    if (has_item(c, "Item_Quiver_Large")) achievements_unlock("minigame_archery");
    if (has_item(c, "Item_Hookshot") || has_item(c, "Item_Longshot")) achievements_unlock("minigame_dampe");
    if (has_item(c, "Item_Token_Gerudo")) achievements_unlock("minigame_gerudo_card");
    if (has_item(c, "Item_Arrow_Ice")) achievements_unlock("minigame_gtg");
}
