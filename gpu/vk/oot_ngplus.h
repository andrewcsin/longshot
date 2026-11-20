/* (longshot) New Game+ (docs/dev/reference/new-game-plus.md): the ids the Insert menu (gpu/vk/vk_menu.cpp) and the game side
   (host/oot_ngplus.c) share. The rows' options are HOS_OPT_NGPLUS* in gpu/vk/vk_api.h; these are the game side's reports,
   rx_option_set(id, value), shown on the New Game+ rows' status line. */
#pragma once

#define OOT_NGPLUS_CYCLE_ID 4080    /* the clears recorded in user/ngplus.json (0 none, -1 the file is unreadable) */
#define OOT_NGPLUS_ACTIVE_ID 4081   /* the New Game+ cycle of the file being played (0: not a New Game+ file, or none loaded) */
#define OOT_NGPLUS_RUN_ID 4082      /* this run's play time, seconds (0 none) */
#define OOT_NGPLUS_BEST_ID 4083     /* the best run's play time, seconds (0 none) */
#define OOT_NGPLUS_RESULT_ID 4084   /* the last Record press's answer: OOT_NGPLUS_RESULT_* */
#define OOT_NGPLUS_SPLIT_ID 4085    /* the dungeon of this run's latest split: its index in OOT_NGPLUS_DUNGEONS + 1 (0 none) */
#define OOT_NGPLUS_SPLIT_TIME_ID 4086   /* that split's run time, seconds */
#define OOT_NGPLUS_SPLIT_BEST_ID 4087   /* that dungeon's best split, seconds (0 none) */
#define OOT_NGPLUS_LOCKED_ID 4088   /* 1: this user folder's save is New Game+, for good (the row stays On) */

/* The run timer's splits: the run time when each dungeon is first entered. OOT_NGPLUS_DUNGEON(map, name): the dungeon's map
   (Sequence_CurrentBanc, as the debug teleport names it, host/hos_main.c oot_destinations; a map whose name starts with it
   and goes on with "_" or ends there) and its name in the menu. The order is the records' (user/ngplus.json "splits"). */
#define OOT_NGPLUS_DUNGEONS(OOT_NGPLUS_DUNGEON) \
    OOT_NGPLUS_DUNGEON("InsideTheDekuTree", "Inside the Deku Tree") \
    OOT_NGPLUS_DUNGEON("DodongoCavern", "Dodongo's Cavern") \
    OOT_NGPLUS_DUNGEON("InsideJabuJabuBelly", "Jabu-Jabu's Belly") \
    OOT_NGPLUS_DUNGEON("ForestTemple", "Forest Temple") \
    OOT_NGPLUS_DUNGEON("FireTemple", "Fire Temple") \
    OOT_NGPLUS_DUNGEON("WaterTemple", "Water Temple") \
    OOT_NGPLUS_DUNGEON("ShadowTemple", "Shadow Temple") \
    OOT_NGPLUS_DUNGEON("SpiritTemple", "Spirit Temple") \
    OOT_NGPLUS_DUNGEON("BottomOfTheWell", "Bottom of the Well") \
    OOT_NGPLUS_DUNGEON("IceCavern", "Ice Cavern") \
    OOT_NGPLUS_DUNGEON("GerudoTrainingGround", "Gerudo Training Ground") \
    OOT_NGPLUS_DUNGEON("InsideGanonCastle", "Ganon's Castle")
#define OOT_NGPLUS_DUNGEON_COUNT 12

enum {
    OOT_NGPLUS_RESULT_NONE = 0,
    OOT_NGPLUS_RESULT_RECORDED = 1,     /* the gear was recorded */
    OOT_NGPLUS_RESULT_NOT_CLEARED = 2,  /* the file loaded has not seen the credits */
    OOT_NGPLUS_RESULT_NO_FILE = 3,      /* no file is loaded */
    OOT_NGPLUS_RESULT_UNREADABLE = 4,   /* user/ngplus.json is there but is not New Game+'s: left alone */
    OOT_NGPLUS_RESULT_WRITE_FAILED = 5, /* user/ngplus.json could not be written */
    OOT_NGPLUS_RESULT_NO_CLEAR = 6,     /* turning On refused: no clear recorded, and the file loaded is not finished */
    OOT_NGPLUS_RESULT_BACKUP_FAILED = 7,/* turning On refused: the saves could not be copied aside */
    OOT_NGPLUS_RESULT_LOCKED = 8        /* turned On: this save is New Game+ now, backed up first */
};
