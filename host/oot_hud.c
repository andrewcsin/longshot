/* The canvas hook asks the existing renderer option callback; no separate saved or latched HUD state. */
#include "../gpu/vk/vk_api.h"

int rx_option(int id, int otherwise);

int hos_oot_hud_hidden(void) {
    return rx_option(HOS_OPT_HUD_MODE, 1) == 0;
}
