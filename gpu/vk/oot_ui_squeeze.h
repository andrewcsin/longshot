// (longshot, nx2/oot_wide.py) Refit cached OoT canvases with the HUD planner's scales.
// The setup hook marks m00 with (1 + 2^-16); whole-picture keep-mask canvases
// retain exactly 2/3840 and are left alone. Both axes are rebuilt from the grid,
// never multiplied cumulatively. The host owns the shape and HUD size policy.
#pragma once
#include <string.h>
#include <math.h>
#include <stdint.h>

#define OOT_UI_BLOCK_BYTES 0x90
#define OOT_UI_MARK (1.0f + 1.0f / 65536.0f)
static inline int oot_ui_squeeze(unsigned char* bytes, unsigned long long n, float qx, float qy, float clip_scale[2]) {
    if (n != OOT_UI_BLOCK_BYTES || !(qx > 0.0f && qx < 2.0f && qy > 0.0f && qy <= 1.0f)) return 0;
    float f[36];
    memcpy(f, bytes, sizeof f);
    if (f[32] != 3840.0f || f[33] != 2160.0f || f[34] != 3840.0f || f[35] != 2160.0f) return 0;
    for (int m = 0; m <= 16; m += 16)
        if (f[m + 1] != 0.0f || f[m + 2] != 0.0f || f[m + 3] != 0.0f || f[m + 4] != 0.0f || f[m + 6] != 0.0f ||
            f[m + 7] != 0.0f || f[m + 12] != 0.0f || f[m + 13] != 0.0f || f[m + 15] != 1.0f || !(f[m] > 0.0f) ||
            f[m + 5] == 0.0f)
            return 0;
    const float grid_x = 2.0f / 3840.0f, grid_y = 2.0f / 2160.0f;
    if (f[0] == grid_x) return 0;   // (unmarked: a full-screen canvas, or one the setup site never saw)
    const float r = f[0] / grid_x;
    if (!(r > 0.1f && r < 2.0f)) return 0;
    if (clip_scale) {
        clip_scale[0] = grid_x * qx * OOT_UI_MARK / f[0];
        clip_scale[1] = grid_y * qy / fabsf(f[5]);
    }
    for (int m = 0; m <= 16; m += 16) {
        f[m] = grid_x * qx * OOT_UI_MARK;
        f[m + 5] = (f[m + 5] < 0.0f ? -grid_y : grid_y) * qy;

    }
    memcpy(bytes, f, sizeof f);
    return 1;
}

// A partial scissor was projected with the cached canvas too. Refit around the
// viewport centre before clipping to the target; a whole-picture scissor stays whole.
static inline void oot_ui_clip_axis(int32_t* start, uint32_t* size, float origin, float span,
                                    uint32_t limit, float scale) {
    if (scale == 1.0f || !(scale > 0.0f) || !isfinite(scale) || !(span > 0.0f)) return;
    const float lo = (float)*start, hi = lo + (float)*size;
    if (lo <= origin && hi >= origin + span) return;
    const float center = origin + span * 0.5f;
    // The game has already clipped an outer edge to the target. Its original
    // extent is lost: keep that half-space open to the edge after refitting.
    const float a = lo <= 0.0f ? 0.0f : fminf((float)limit, fmaxf(0.0f, floorf(center + (lo - center) * scale)));
    const float b = hi >= (float)limit ? (float)limit : fminf((float)limit, fmaxf(a, ceilf(center + (hi - center) * scale)));
    *start = (int32_t)a, *size = (uint32_t)(b - a);
}
