/* The Insert menu's Skip title screen row: direct loading of the most recent compatible save (oot_autoload.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* The newest progress.sav under a numeric user_dir/save/<profile>/slot_* folder that has a caption.sav, as its mtime in
   seconds since the epoch (0: none). path, when given, is set to the file found. */
uint64_t hos_oot_newest_save(const char *user_dir, char *path, size_t size);

/* The live caption list and the startup fallback notices (oot_autoload_runtime.c). */
int hos_oot_autoload_pick(unsigned slot);   /* 1 picked, 0 not ready, -1 unavailable */
void hos_oot_autoload_no_save(void);
void hos_oot_autoload_restart(void);

/* (tests) forget the run's state, as after a restart. */
void hos_oot_autoload_reset(void);
