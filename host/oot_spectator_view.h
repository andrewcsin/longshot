/* (longshot) The spectator's view matrix: down but not out's camera while a player watches a friend (host/oot_coop_downed.c decides where; host/hos_main.c
   hos_oot_free_view puts the result in the gameplay view). The three rows of the game's view matrix (four floats each, row after row) for a camera at `eye`
   looking at `target`, made as the free camera makes its own (oot_build_free_view: the yaw and the pitch from the eye and the target, the rows are the three
   axes and minus each one's dot product with the eye). 1 when it made them; 0, with `out` untouched, when a number is not finite or the two points are one. */
#pragma once
#include <math.h>

static inline int oot_spectator_matrix(const double eye[3], const double target[3], float out[12]) {
    for (int i = 0; i < 3; i++)
        if (!isfinite(eye[i]) || !isfinite(target[i])) return 0;
    const double x = eye[0] - target[0], y = eye[1] - target[1], z = eye[2] - target[2];
    if (x * x + y * y + z * z < 1e-6) return 0;
    const double yaw = atan2(x, z), pitch = atan2(y, sqrt(x * x + z * z));
    const double sy = sin(yaw), cy = cos(yaw), sp = sin(pitch), cp = cos(pitch);
    const double axes[3][3] = {{cy, 0, -sy}, {-sp * sy, cp, -sp * cy}, {cp * sy, sp, cp * cy}};
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) out[row * 4 + col] = (float)axes[row][col];
        out[row * 4 + 3] = (float)-(axes[row][0] * eye[0] + axes[row][1] * eye[1] + axes[row][2] * eye[2]);
    }
    return 1;
}
