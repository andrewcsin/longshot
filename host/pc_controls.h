/* (longshot) Optional keyboard gameplay actions (renderer API 23). */
#pragma once
#include "../gpu/vk/vk_api.h"
MkwVkPcControls *hos_pc_controls(void);
void rx_pc_menu_tick(void *ctx, uint64_t screen);
