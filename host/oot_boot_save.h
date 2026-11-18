/* (longshot) HOS_OOT_BOOT_SAVE: the game starts in a save, with no title screen and no presses (oot_boot_save.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Whether a read of this game file is one hos_oot_boot_save_file wants (the title's graph, with the switch on): cheap, so
   the reader asks before it looks up the file's size. */
int hos_oot_boot_save_wants(const char *guest_path);

/* After each read of a game file (host/nn_fs.c, read_at): the title's graph, read whole, is changed to load the save
   (oot_title_graph.h) when the switch is on and the save it names is there. */
void hos_oot_boot_save_file(const char *guest_path, uint8_t *data, uint64_t got, int64_t offset, uint64_t file_size);

/* At each controller read while the game starts (host/oot_autoload.c): once the title's graph has started, the save is
   put where a pick on the save list puts it. 1 while the switch carries the start (the Skip title row's presses stand
   down), 0 otherwise. */
int hos_oot_boot_save_tick(void);

/* The save slot the switch names (0 to 5), from HOS_OOT_BOOT_SAVE and the saves in user_dir, or -1: off, no such save,
   or one it does not load (Master Quest's slots). Logs why once. */
int hos_oot_boot_save_slot(const char *user_dir, const char *value);

/* The start's state for the control bridge's status (host/control.h, boot_save): off, waiting, picked, loaded, refused,
   failed. Chooses nothing itself (it may be asked before the host knows its user folder). */
const char *hos_oot_boot_save_state(void);

/* (tests) forget the run's state. */
void hos_oot_boot_save_reset(void);
