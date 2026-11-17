// SPDX-License-Identifier: GPL-3.0-or-later
// The flip-book flame's sprites as lights (docs/ray-tracing.md, The flame as drawn this frame): the checks a sprite read by the vertex stage's interpreter (rt_spv_vm.h) must pass before it is a quad of the
// emitter list, the quad's two triangles, and the rule for a stack of alpha-blended sprites. Nothing of Vulkan here: the numbers come through `Sprite`, so the rules are tested without a game.
//
// The interpreter has not run on a real draw before this build, so every number it gives is looked at before it can make a light: a wrong reading is not a light this frame and is counted by reason.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mkwvk::rt_flame_sprite {

constexpr float kOriginBound = 3.0f;     // (metres: a sprite's centre lies within this of its record's own origin. The torch's puffs rise 1.2 m and spread 0.6 m from it; three metres is twice that, and a reading
                                         // that puts a quad further is wrong, not a bigger flame)
constexpr float kSparkSize = 0.10f;      // (metres: smaller than this on its longest side, a sprite is a few pixels: a spark, no light. The torch run's sprites of f3d0fe92d13a5590 were 1.7 to 5.1 cm: sparks that made 147 lights of no power at 4 cm)
constexpr float kSizeMax = 5.0f;         // (metres: a larger quad is not a flame's puff)
constexpr float kLayerMax = 4096.0f;     // (the flip-book layer a record can give: the array's depth clamps it again in the job)
constexpr float kColourMax = 1000.0f;    // (a colour or weight component)
constexpr float kOpacityMax = 8.0f;
constexpr float kUvMax = 8.0f;           // (texture coordinates: a quad's are in 0 to 1; a flip-book may offset them)
constexpr uint32_t kLanes = 8;           // (sprites of one flame that are lights at once: the largest by size stand, the rest are counted)
constexpr uint32_t kSlots = 192;         // (material slots reserved for the sprites' records: kLanes for each flame, 24 flames)

enum class Why : uint32_t { kOk = 0, kNotFinite, kFarFromOrigin, kSpark, kTooLarge, kLayer, kColour, kOpacity, kUv, kNoOrigin, kLanesFull, kNoSlot, kCount };
inline const char* why_name(Why w) {
    static const char* const names[static_cast<size_t>(Why::kCount)] = {"ok", "not finite", "far from its record's origin", "a spark (under 10 cm)", "larger than 5 m", "flip-book layer out of range", "colour out of range",
                                                                       "opacity out of range", "texture coordinates out of range", "no origin read", "more than 8 sprites in the flame", "no slot for its record"};
    return names[static_cast<size_t>(w)];
}

/// One sprite as the vertex stage puts it (emit::FlipSprite's numbers) with the origin of its record
struct Sprite {
    float corner[4][3]{}, uv[4][2]{};
    float layer = 0, in4[4]{}, in5[4]{}, in12[4]{}, opacity = 0, size = 0;
    float origin[3]{};
    bool has_origin = false;
};

inline bool finite3(const float* v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

/// The centre of the quad: the mean of its four corners
inline void centre_of(const Sprite& s, float out[3]) {
    for (int c = 0; c < 3; c++) out[c] = 0.25f * (s.corner[0][c] + s.corner[1][c] + s.corner[2][c] + s.corner[3][c]);
}

/// Whether a sprite may be a light, in the order of the reasons
inline Why check(const Sprite& s) {
    for (int k = 0; k < 4; k++)
        if (!finite3(s.corner[k]) || !std::isfinite(s.uv[k][0]) || !std::isfinite(s.uv[k][1])) return Why::kNotFinite;
    if (!s.has_origin || !finite3(s.origin)) return Why::kNoOrigin;
    float c[3];
    centre_of(s, c);
    const float dx = c[0] - s.origin[0], dy = c[1] - s.origin[1], dz = c[2] - s.origin[2];
    if (!(dx * dx + dy * dy + dz * dz <= kOriginBound * kOriginBound)) return Why::kFarFromOrigin;
    if (!std::isfinite(s.size) || !(s.size >= kSparkSize)) return Why::kSpark;
    if (!(s.size <= kSizeMax)) return Why::kTooLarge;
    if (!std::isfinite(s.layer) || s.layer < -0.5f || s.layer > kLayerMax) return Why::kLayer;
    for (int k = 0; k < 4; k++)
        if (!std::isfinite(s.in4[k]) || !std::isfinite(s.in5[k]) || !std::isfinite(s.in12[k]) || std::fabs(s.in4[k]) > kColourMax || std::fabs(s.in5[k]) > kColourMax || std::fabs(s.in12[k]) > kColourMax) return Why::kColour;
    if (!std::isfinite(s.opacity) || s.opacity < 0.0f || s.opacity > kOpacityMax) return Why::kOpacity;
    for (int k = 0; k < 4; k++)
        if (std::fabs(s.uv[k][0]) > kUvMax || std::fabs(s.uv[k][1]) > kUvMax) return Why::kUv;
    return Why::kOk;
}

/// The quad's two triangles (a strip's corners 0 1 2 3: 0 1 2 and 2 1 3), nine floats each
inline void triangles(const Sprite& s, float out[18]) {
    static const int order[6] = {0, 1, 2, 2, 1, 3};
    for (int t = 0; t < 6; t++)
        for (int c = 0; c < 3; c++) out[3 * t + c] = s.corner[order[t]][c];
}
inline float area(const Sprite& s) {
    float t[18];
    triangles(s, t);
    double a = 0;
    for (int k = 0; k < 2; k++) {
        const float* p = t + 9 * k;
        const float u[3] = {p[3] - p[0], p[4] - p[1], p[5] - p[2]}, v[3] = {p[6] - p[0], p[7] - p[1], p[8] - p[2]};
        const float c[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        a += 0.5 * std::sqrt(static_cast<double>(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
    }
    return static_cast<float>(a);
}

/// The upper bound of a sprite's opacity: the weights and the opacity with the texture's alpha taken as 1 (the texture's own is read on the GPU)
inline float opacity_bound(const Sprite& s) { return std::clamp(s.in4[3] * s.in12[3], 0.0f, 1.0f) * std::clamp(s.opacity, 0.0f, 1.0f); }

/// The game blends the flip-book sprites with source alpha and destination one minus source alpha, so a sprite drawn after another hides what is behind it by its opacity: the light a stack gives towards the
/// camera is the sum of each sprite's `c a` times, for each, the product of (1 - a) of the sprites nearer to the camera that overlap it on the screen, not the plain sum. The factor of sprite i: the sprites
/// nearer to the eye than i whose angular disc (radius the half size over the distance) meets i's; the share of i they cover is taken as linear in the overlap, from 0 where the discs touch to 1 where the
/// smaller lies within the other; each hides that share by its opacity bound (an overestimate of the texture's, so the factor is a lower bound). `eye`: the camera; returns one factor in 0..1 per sprite
inline std::vector<float> transmittance(const std::vector<Sprite>& sprites, const float eye[3]) {
    const size_t n = sprites.size();
    std::vector<float> t(n, 1.0f);
    struct Disc {
        float dir[3], dist, radius, opacity;
    };
    std::vector<Disc> d(n);
    for (size_t i = 0; i < n; i++) {
        float c[3];
        centre_of(sprites[i], c);
        const float v[3] = {c[0] - eye[0], c[1] - eye[1], c[2] - eye[2]};
        const float len = std::max(std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), 1e-4f);
        d[i] = {{v[0] / len, v[1] / len, v[2] / len}, len, std::atan2(0.5f * sprites[i].size, len), opacity_bound(sprites[i])};
    }
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < n; j++) {
            if (i == j || !(d[j].dist < d[i].dist)) continue;   // (only a nearer sprite hides)
            const float cosang = std::clamp(d[i].dir[0] * d[j].dir[0] + d[i].dir[1] * d[j].dir[1] + d[i].dir[2] * d[j].dir[2], -1.0f, 1.0f);
            const float theta = std::acos(cosang), reach = d[i].radius + d[j].radius, small = std::min(d[i].radius, d[j].radius);
            if (!(theta < reach)) continue;
            const float covered = small > 0.0f ? std::clamp((reach - theta) / (2.0f * small), 0.0f, 1.0f) : 0.0f;
            t[i] *= 1.0f - d[j].opacity * covered;
        }
    return t;
}

}  // namespace mkwvk::rt_flame_sprite
