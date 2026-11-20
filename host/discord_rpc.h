/* (longshot) The Discord status's transport (host/discord_rpc.c): the connection to a Discord client on this PC, the rate
   of its writes and the switch of system/discord, the mod that chooses what the status says. */
#pragma once
#include <stdint.h>

/* hos_main.c, once the game starts (not for --prepare-shaders): longshot/presence hooked and the thread started, unless
   HOS_DISCORD=0 */
void hos_discord_start(void);
/* HOS_DISCORD unset or on: the status may run this game (then system/discord is found at the start: host/mods.c) */
int hos_discord_wanted(void);
/* longshot/presence's host hooked (host/modapi/presence.c), and the game's start time taken: hos_discord_start's first step */
void hos_discord_hook(void);
/* One step of the thread, at now (ms, a monotonic clock): every 500 ms. With the Insert menu's row off, nothing but the
   options file read every 15 s: no connection tried, the mod stopped. The tests (tests/test_discord_activity.py) call it */
void hos_discord_step(uint64_t now);
/* How many times a connection has been tried (each tries discord-ipc-0..9): the tests' */
int hos_discord_connects(void);
