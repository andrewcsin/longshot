/* Auto-jump (Gameplay's row, HOS_OPT_AUTO_JUMP): nx2/oot_patches.py patch_autojump asks here, where Link's walk and roll
   selectors would pick their fall on losing the ground, whether to pick the jump instead. A roll jumps; off the walk
   selector only a run does (forward speed above 5.0: a walk measured 4.45 to 4.5, a run 5.31), as on the N64. */
#include "../gpu/vk/vk_api.h"

int rx_option(int id, int otherwise);

int hos_oot_autojump(int roll, float speed) {
    if (!rx_option(HOS_OPT_AUTO_JUMP, 0)) return 0;
    return roll || speed > 5.0f;
}
