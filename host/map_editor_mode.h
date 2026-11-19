/* (longshot) The map editor's mode, as the host sees it (gpu/vk/vk_editor.cpp decides it; HOS_OPT_MAP_EDITOR, gpu/vk/vk_api.h).
   Off unless HOS_MAP_EDITOR=1 is set: with it unset the switch is one cached read and nothing asks the renderer.
   While it is on (host/nn_hid.c, host/display.c, host/posix/display_sdl.c): the free camera answers without the debug tools (the
   renderer's option 36 says so), the cursor is free and the mouse's presses and wheel come to the renderer as in a menu, and
   no button reaches the game. Leaving it puts all back: each reader looks at the option again every time. */
#pragma once
#ifndef LONGSHOT_ENV_H
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "../gpu/vk/vk_api.h"

int rx_option(int id, int otherwise);   /* (host/rx_backend.c: the renderer's answer, otherwise before it has started) */

static inline int hos_map_editor_switch(void) {
    static int on = -1;
    if (on < 0) on = env_on("HOS_MAP_EDITOR") ? 1 : 0;
    return on;
}

/* the editor mode is on now */
static inline int hos_map_editor_active(void) { return hos_map_editor_switch() && rx_option(HOS_OPT_MAP_EDITOR, 0) != 0; }
