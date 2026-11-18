/* (longshot) Save backups outside the game folder: host/save_backup.c */
#pragma once
#include <stddef.h>

/* The backups' folder: HOS_SAVE_BACKUPS, else the launcher's and scripts/longshot_saves.py's (docs/saves.md):
   %LOCALAPPDATA%\Longshot\oot-save-backups on Windows, $XDG_DATA_HOME/longshot/save-backup
   (~/.local/share/longshot/save-backup) on Linux. 0: no such place */
int hos_save_backups_dir(char *out, size_t cap);
/* At start, once the user folder is known (user_given: --user named it): whether this run's saves are the player's own
   (see save_backup.c), then an empty save folder restored from the newest backup and this start's saves backed up */
void hos_save_backup_start(const char *user_dir, int user_given);
/* A copy of <user_dir>/save as a new backup, when something there is newer than the last backup; the oldest past 20 go.
   1: one was made */
int hos_save_backup(const char *user_dir, const char *why);
/* hos_save_backup at most once every 20 s, for the game's commits of its save data (nn::fs::Commit), when the start
   allowed it */
void hos_save_backup_on_commit(const char *user_dir);
/* <user_dir>/save holds no file at all and a backup exists: the newest one copied in. 1: restored */
int hos_save_restore_if_empty(const char *user_dir);
