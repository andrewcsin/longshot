// The path-traced mode's denoiser (D1): the rules without Vulkan, tested by tests/test_rt_pd.cpp. Ours, not #727's. docs/ray-tracing.md, Path-traced mode, D1.
//
// The two signals the trace pass keeps apart (rt_pt_policy.h, planes kPlaneDiffuse and kPlaneSpecular: the diffuse irradiance without the albedo, the specular light without its albedo, each with its hit
// distance) are made into a picture that is usable while the camera moves: a temporal pass carries the history through the motion (the game's own previous matrices; a tap is kept only where the surface there
// is the same one), a few a-trous steps filter what the history has not yet made smooth (more where it is short), and the albedos are put back. A still camera is the same pass with a long memory: the history
// is the running mean the mode had before, and the filter's share falls away as it grows, so the picture the still camera converges to is the mean's.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mkwvk::rt_pd {

/// The denoiser's switches, live through the control file (RX_VK_RT_PT_CTL) and from the environment (RX_VK_RT_PT_DENOISE and the others) at the start
struct Settings {
    bool on = true;           // (denoise=1: the picture shows while the camera moves; 0: the game's own picture then, the mean restarting when the camera stops)
    bool plugin = false;      // (denoise=2: the same, made by the denoiser plug-in when it is there: vk_rt_nrd.cpp; the mode's own when it is not)
    int passes = 3;           // (a-trous steps, 0..5: the steps are 1, 2, 4, ... texels apart)
    int move_cap = 8;         // (the history's longest memory while the camera moves, in frames)
    int keep = 2;             // (the memory the history is cut to on the first frame the camera stands: what it carried is resampled, and blurred by that)
    int fade = 64;            // (the history length at which the filter has gone; it starts to give way at a quarter of it)
    float clamp_k = 4.0f;     // (a sample may be this many standard deviations above the history's mean (and a tenth above it) once the history is 4 frames long)
    float sigma_l = 4.0f;     // (the filter's luminance edge, in standard deviations of the signal's own estimate)
    float sigma_z = 0.02f;    // (the filter's distance edge, as a share of the distance, at one texel)
    float sigma_n = 64.0f;    // (the filter's normal edge: the cosine to this power)
    bool virtual_motion = true;   // (a smooth surface's specular history is looked for where its reflection was seen, by the hit distance)
    float virtual_rough = 0.4f;   // (the roughness below which that is done)
};

enum class View : uint8_t { kNone, kHistory, kValid, kFilteredDiffuse, kFilteredSpecular };   // (the denoiser's own views: the numbers 12 to 15 in the trace pass's list are the first four)
inline constexpr int kFirstView = 12;
inline View view_of(int pt_view) { return pt_view >= kFirstView && pt_view < kFirstView + 4 ? static_cast<View>(pt_view - kFirstView + 1) : View::kNone; }

/// One word of the control file or the environment: name=value
inline bool word(Settings& s, const char* w) {
    const auto value = [&](const char* name) -> const char* {
        const size_t n = std::strlen(name);
        return !std::strncmp(w, name, n) && w[n] == '=' ? w + n + 1 : nullptr;
    };
    const auto num = [](const char* v, float lo, float hi, float otherwise) {
        const double d = std::atof(v);
        return d >= lo && d <= hi ? static_cast<float>(d) : otherwise;
    };
    const char* v;
    if ((v = value("denoise"))) s.on = std::atoi(v) != 0, s.plugin = std::atoi(v) == 2;
    else if ((v = value("dnpasses"))) s.passes = std::min(std::max(std::atoi(v), 0), 5);
    else if ((v = value("dncap"))) s.move_cap = std::min(std::max(std::atoi(v), 1), 1024);
    else if ((v = value("dnkeep"))) s.keep = std::min(std::max(std::atoi(v), 1), 1024);
    else if ((v = value("dnfade"))) s.fade = std::min(std::max(std::atoi(v), 4), 1024);
    else if ((v = value("dnclamp"))) s.clamp_k = num(v, 0.5f, 100.0f, s.clamp_k);
    else if ((v = value("dnsigl"))) s.sigma_l = num(v, 0.1f, 100.0f, s.sigma_l);
    else if ((v = value("dnsigz"))) s.sigma_z = num(v, 0.0001f, 1.0f, s.sigma_z);
    else if ((v = value("dnsign"))) s.sigma_n = num(v, 1.0f, 1000.0f, s.sigma_n);
    else if ((v = value("dnvirtual"))) s.virtual_motion = std::atoi(v) != 0;
    else if ((v = value("dnvirtualrough"))) s.virtual_rough = num(v, 0.0f, 1.0f, s.virtual_rough);
    else return false;
    return true;
}
inline Settings from_env() {
    Settings s;
    static const struct { const char* env; const char* word; } map[] = {
        {"RX_VK_RT_PT_DENOISE", "denoise"}, {"RX_VK_RT_PT_DNPASSES", "dnpasses"}, {"RX_VK_RT_PT_DNCAP", "dncap"},       {"RX_VK_RT_PT_DNKEEP", "dnkeep"},         {"RX_VK_RT_PT_DNFADE", "dnfade"},
        {"RX_VK_RT_PT_DNCLAMP", "dnclamp"}, {"RX_VK_RT_PT_DNSIGL", "dnsigl"},     {"RX_VK_RT_PT_DNSIGZ", "dnsigz"},     {"RX_VK_RT_PT_DNSIGN", "dnsign"},         {"RX_VK_RT_PT_DNVIRTUAL", "dnvirtual"},
        {"RX_VK_RT_PT_DNVIRTUALROUGH", "dnvirtualrough"}};
    for (const auto& m : map) {
        const char* e = std::getenv(m.env);
        if (!e || !*e) continue;
        char text[96];
        std::snprintf(text, sizeof text, "%s=%s", m.word, e);
        word(s, text);
    }
    return s;
}

/// The history's longest memory this frame: the long one while the camera stands, the short one while it moves
inline int cap_for(bool moved, int cap, const Settings& s) { return moved ? std::min(s.move_cap, cap) : cap; }
/// The memory the history is cut to this frame, -1 none: on the first frame after the camera stopped (still_frames counts the frames it has stood, 1 on the first)
inline int keep_for(bool moved, uint32_t still_frames, const Settings& s) { return !moved && still_frames == 1 ? s.keep : -1; }
/// The share of the filtered signal in the picture for a history n frames long: all of it up to a quarter of the fade, none from the fade on, a smooth step between
inline float filter_share(float n, int fade) {
    const float lo = 0.25f * static_cast<float>(fade), hi = static_cast<float>(fade);
    const float t = std::min(std::max((n - lo) / (hi - lo), 0.0f), 1.0f);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}
/// Whether a surface of this roughness has its specular history looked for by the virtual place (the reflection's), and the hit distance is a real one
inline bool use_virtual(const Settings& s, float rough, float hit_t, float no_hit) { return s.virtual_motion && rough < s.virtual_rough && hit_t < no_hit; }
/// The running mean's weight of a new sample: 1 / the history's new length (the first sample has all of it)
inline float blend(float history_n, int cap) { return 1.0f / static_cast<float>(std::min(static_cast<int>(history_n) + 1, std::max(cap, 1))); }
/// The a-trous step of iteration i, in texels
inline int atrous_step(int i) { return 1 << i; }

}  // namespace mkwvk::rt_pd
