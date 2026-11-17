// A remembered copy that the game has replaced (docs/ray-tracing.md, "Kept copies the game has replaced"; keptgone=0|1): the store keeps a static model the camera drew once, for when it is behind the camera or off
// screen. A level of detail the game swapped for another (the tree's 46-triangle far picture, 18 m tall, once the camera is near and the game draws the crown) is kept all the same, last drawn by the camera 600 frames
// ago, class 0x02 beside the near model, and its silhouette is a solid block in the sun's shadow. What tells it from a model that is merely out of sight is where the camera looks: a copy whose sphere lies WHOLLY
// in the camera's view volume, nearer than the distance it was last drawn at, that neither the camera's pre-pass nor a sun cascade has drawn for a few frames, is no longer in the game (the cascades draw every caster
// within their reach whatever the camera sees, so one merely hidden behind a house is still drawn there; a model behind the camera, off screen or beyond the cascades' reach is not judged at all).
// Nothing of Vulkan here (tests/test_rt_kept_gone.cpp builds it).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mkwvk::rt::kept_gone {

/// Whether a sphere lies wholly inside a view-projection's volume (row-major rows x, y, w; z is not looked at: the camera's own far plane is the game's draw distance, taken care of by the distances), with a margin
/// of `edge` of the half width, and in front of the camera by `near_w` in w
inline bool sphere_inside(const float vp[16], const float c[3], float r, float edge = 0.9f, float near_w = 0.3f) {
    const auto row = [&](int i, float* norm) {
        *norm = std::sqrt(vp[i * 4] * vp[i * 4] + vp[i * 4 + 1] * vp[i * 4 + 1] + vp[i * 4 + 2] * vp[i * 4 + 2]);
        return vp[i * 4] * c[0] + vp[i * 4 + 1] * c[1] + vp[i * 4 + 2] * c[2] + vp[i * 4 + 3];
    };
    float nx, ny, nw;
    const float x = row(0, &nx), y = row(1, &ny), w = row(3, &nw);
    const float wmin = w - r * nw;   // (the least w of any point of the sphere)
    if (!(wmin > near_w)) return false;
    return std::fabs(x) + r * nx < edge * wmin && std::fabs(y) + r * ny < edge * wmin;
}

/// The p-th share (0 to 1) of the values, 0 when there are fewer than `least`: how far the sun's cascades drew casters from the camera this frame
inline float percentile(std::vector<float>& v, float p, size_t least = 24) {
    if (v.size() < least) return 0.0f;
    const size_t k = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<float>(v.size())));
    std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(k), v.end());
    return v[k];
}

struct Copy {
    float center[3] = {}, radius = 0.0f;   // (world)
    uint64_t seen = 0;                     // (the frame the camera's pre-pass last drew it)
    uint64_t cascade_seen = 0;             // (the frame a sun cascade last drew it)
    float seen_distance = 0.0f;            // (metres from the camera when the pre-pass last drew it)
    bool cascade_known = false;            // (a sun cascade has drawn this very geometry key: the cascades draw it each frame while it is in the game)
};
struct View {
    const float* vp = nullptr;             // (the camera's view-projection, row major)
    float eye[3] = {};
    uint64_t frame = 0;
    float cascade_reach = 0.0f;            // (0: not known this frame: nothing is judged)
    uint32_t frames = 20;                  // (how long no pass may have drawn it)
};

/// The distance from the camera to the copy's centre
inline float distance_to(const View& v, const Copy& c) {
    return std::sqrt((c.center[0] - v.eye[0]) * (c.center[0] - v.eye[0]) + (c.center[1] - v.eye[1]) * (c.center[1] - v.eye[1]) + (c.center[2] - v.eye[2]) * (c.center[2] - v.eye[2]));
}

/// Whether the cascades' own draws are the proof: the copy's geometry is one they draw, it is within their reach, and no pass has drawn it for `frames` frames. The camera's view does not matter then: the cascades draw every
/// caster near the camera whatever the camera sees (a player looking down at a shadow does not see the crown that casts it)
inline bool proven_by_cascades(const View& v, const Copy& c) {
    if (v.cascade_reach <= 0.0f || !c.cascade_known) return false;
    if (v.frame - c.seen <= v.frames || v.frame - c.cascade_seen <= v.frames) return false;
    return distance_to(v, c) <= 0.9f * v.cascade_reach;
}

/// The copy is no longer in the game: proven by the cascades (above), or, for a geometry no cascade draws, not drawn by the pre-pass for `frames` frames while it lies wholly in view, nearer than it was last drawn (a
/// little over) and within the cascades' reach
inline bool superseded(const View& v, const Copy& c) {
    if (proven_by_cascades(v, c)) return true;
    if (!v.vp || v.cascade_reach <= 0.0f) return false;
    if (v.frame - c.seen <= v.frames || v.frame - c.cascade_seen <= v.frames) return false;
    const float d = distance_to(v, c);
    if (d > c.seen_distance * 1.1f + 2.0f || d > 0.9f * v.cascade_reach) return false;
    return sphere_inside(v.vp, c.center, c.radius);
}

}  // namespace mkwvk::rt::kept_gone
