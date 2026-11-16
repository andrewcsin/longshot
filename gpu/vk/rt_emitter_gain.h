// The live "Ray tracing: lantern light" row (docs/ray-tracing.md): the Graphics tab's row and its F5 / F6 keys scale, while the game runs, the strength of the
// lights we make from the lanterns' bulbs, glass and window panes (vk_rt_emitters.cpp). The row's value is a step; a step multiplies the gain by kGainFactor, the
// middle step is exactly 1. The gain is applied when the lights are given to the passes (rt_emitters_policy.h apply_gain), never stored in a light.
// Not saved: every start is RX_VK_RT_EMITTER_GAIN's nearest step (x0.0859 unset). Nothing of Vulkan here, so that tests/test_rt_emitter_gain.py can build and run these
// rules without the game.
#pragma once

#include <cmath>
#include <cstdio>

namespace mkwvk::rt {

constexpr int kGainMid = 18;          // the step of gain 1
constexpr int kGainSteps = 2 * kGainMid;   // the last step (the first is 0): 1.25^-18 = 0.018 to 1.25^18 = 55.5
constexpr float kGainFactor = 1.25f;
constexpr int kGainDefaultStep = kGainMid - 11;   // x0.0859, where a start without RX_VK_RT_EMITTER_GAIN is (rt_emitters_policy.h Tuning::gain: chosen by eye, 2026-11-16)

inline int gain_clamped(int step) { return step < 0 ? 0 : step > kGainSteps ? kGainSteps : step; }

/// The gain of a step (the row's value; one outside the row is its nearest end): the middle step is exactly 1
inline float gain_of(int step) {
    const int s = gain_clamped(step);
    return s == kGainMid ? 1.0f : static_cast<float>(std::pow(static_cast<double>(kGainFactor), s - kGainMid));
}

/// The step nearest a gain, by ratio (RX_VK_RT_EMITTER_GAIN at the start): 0 and less the first, a number that is not one the middle
inline int step_of(float gain) {
    if (!std::isfinite(gain)) return kGainMid;
    if (!(gain > 0.0f)) return 0;
    return gain_clamped(static_cast<int>(std::lround(std::log(static_cast<double>(gain)) / std::log(static_cast<double>(kGainFactor)))) + kGainMid);
}

/// The row's text: "x0.64"
inline const char* gain_text(int step) {
    static char buf[16];
    std::snprintf(buf, sizeof buf, "x%.3g", static_cast<double>(gain_of(step)));
    return buf;
}

/// The row's value after a key: one step down (dir < 0) or up, stopping at the ends
inline int gain_stepped(int step, int dir) { return gain_clamped(gain_clamped(step) + (dir < 0 ? -1 : 1)); }

/// For the log: whether the row's step is not the one seen at the call before (the first call: the start's step, told once)
inline bool gain_changed(int step) {
    static int seen = -1;
    const int now = gain_clamped(step);
    const bool differs = now != seen;
    seen = now;
    return differs;
}

}  // namespace mkwvk::rt
