/* The Audio tab's Disable low health audio (longshot). At low health Link's update (f_804caa80) pulses: its block at 0x804d24b8
   restarts a state of Link's and plays the game's sound-link trigger HeartAlert (the beep, SE_Sys_HeartAlert) through
   f_8045fbd0. nx2/oot_patches.py's patch_heart_alert asks this file at the block's start; with the row On the block is
   skipped, so the pulse never starts: no beep, and no red flash on Link. The hearts' own glow (the heart meter's Pinch
   animation) and every other sound stay.

   Called on the game's thread only. */
#include "hos.h"
#include "../gpu/vk/vk_api.h"

int rx_option(int id, int otherwise);

/* nx2/oot_patches.py, where Link's update would pulse: 1 to skip it */
int hos_low_health_audio_disabled(void) {
    static int said_off, said_on;
    const int off = rx_option(HOS_OPT_DISABLE_LOW_HEALTH_AUDIO, 0) != 0;
    if (off && !said_off) said_off = 1, hos_log("low health audio: disabled, the game's low-health pulse skipped");
    if (!off && !said_on) said_on = 1, hos_log("low health audio: the game's low-health pulse plays");
    return off;
}
