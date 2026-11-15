/* The canvas hook reads the renderer's restart-tracked startup value, not the row saved for the next start. */
#include "../gpu/vk/vk_api.h"

int rx_option(int id, int otherwise);

int hos_oot_hud_hidden(void) {
    return rx_option(HOS_OPT_HUD_MODE, 1) == 0;
}
