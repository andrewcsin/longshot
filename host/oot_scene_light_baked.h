/* (longshot) The baked light list's own half of host/oot_scene_light.c (host/oot_scene_light_baked.c): its table, which sl_load fills and
   sl_free empties. The public functions are in oot_scene_light.h. */
#pragma once
#include <stddef.h>

/* Reads the scene's list (replacing the one held). 1 read; 0 with the reason in why and none held; -1 out of memory */
int slb_load(const char *scene, char *why, size_t cap);
void slb_free(void);
