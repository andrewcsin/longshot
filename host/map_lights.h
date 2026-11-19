/* (longshot) The map-lights feed (HOS_MAP_LIGHTS=1; docs/development.md, "Feeding the editor's lights to the game"; docs/map-data.md, "What the feed
   writes"): the lights, the changes to the game's lights and the ambient that the map editor saved per scene (`<scene>.json` in the maps folder)
   are served to the game as the lighting files it reads itself, so its own light manager and shaders do the lighting. Off by default: with the
   switch unset nothing here runs, no file is read and the file layer takes one test of `hos_map_lights_on`. */
#pragma once
#include <stddef.h>

/* 1 once the feed has files to serve (host/mods.c asks before every call into the feed); 0 otherwise, whatever the switch says */
extern volatile int hos_map_lights_on;

/* host/hos_main.c, with HOS_MAP_LIGHTS set, after the mods are indexed: reads the maps folder, plans the substitute files from the game's own
   (host/map_lights_build.h) and arms the serving. Logs a summary */
void hos_map_lights_init(void);

/* host/mods.c: the host path of the file the feed serves for the RomFS path rel ("System/GameGraphics/x.bgyml", the case the game gives), made at
   its first open in the game's cache/map-lights folder; 1 with one, 0 for a path the feed does not serve */
int hos_map_lights_romfs(const char *rel, char *out, size_t cap);
