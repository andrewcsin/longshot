// SPDX-License-Identifier: GPL-3.0-or-later
// Which cut-out instances the game fades out by a term of its program, for the rays (docs/ray-tracing.md, "Cut-outs that fade out"). rt_fade_spirv.h says, for one draw, how much of the model the program's discard
// takes beyond the texture's alpha, the share 0 (all drawn) to 1 (nothing drawn), at the model's nearest and its farthest point to the camera. A model the game draws none of casts no shadow and
// shows nothing in a reflection, whatever the texture's alpha is; the scene took it as its silhouette. The rule here: the instance is left out of every ray (mask 0, as glass is) while the share is at
// 1 or past kHide, and comes back below kShow. Two values, so that a tree whose share crosses the fade as the camera moves does not flicker: between them an instance stays as it was. A share
// between 0 and kHide is a partial fade (a dither, a noise dissolve): the model is taken as today, whole, with no partial transparency in a ray. Nothing of Vulkan here (tests/test_rt_fadeout.cpp).
#pragma once

#include <algorithm>

namespace mkwvk::rt_fade {

constexpr float kHide = 0.85f;   // (an instance goes when this much of it or more is discarded at its nearest point to the camera, and so at all: the share is the smaller of its two ends')
constexpr float kShow = 0.60f;   // (and comes back when less than this is)

/// The share of a model, from the share at its nearest point to the camera and at its farthest: the smaller, so that a model is left out only when even its better end is mostly discarded (a model
/// the game fades in toward the distance is drawn at its far end, one it fades out is drawn at its near end)
inline float share_of(float at_nearest, float at_farthest) { return std::min(at_nearest, at_farthest); }

/// Whether an instance is taken by no ray, given whether it was and its share now (a share not a number, or under 0, is 0: drawn)
inline bool hidden(bool was, float share) {
    if (!(share >= 0.0f)) share = 0.0f;
    return was ? share >= kShow : share >= kHide;
}

/// The statistics' class of a share: 0 all drawn, 1 between, 2 nothing drawn (exactly 1)
inline int share_class(float share) { return share >= 1.0f ? 2 : share > 0.0f ? 1 : 0; }

}  // namespace mkwvk::rt_fade
