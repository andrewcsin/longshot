/* (longshot) Whether the free camera (the Debug tab's, and the map editor's) takes its inputs: the game's window must be in front,
   so a game left in the background never flies its camera. A headless run (HOS_HEADLESS, the control bridge's test profile) has no
   window at all: it counts as in front, for this control only, so a scripted run can steer the camera with the bridge's sticks. */
#pragma once
#ifndef LONGSHOT_ENV_H
#include "../gpu/vk/compat/longshot_env.h"
#endif

static inline int hos_free_camera_has_front(unsigned long foreground_pid, unsigned long own_pid) {
    static int headless = -1;
    if (headless < 0) headless = env_on("HOS_HEADLESS") ? 1 : 0;
    return headless || foreground_pid == own_pid;
}
