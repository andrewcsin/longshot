// Window glass that lets rays through (vk_rt_glass.cpp, docs/ray-tracing.md, Emission and openings): the pure rules, with no Vulkan in them, so that tests/test_rt_glass.py builds and runs them.
//
// THE PROBLEM. A window pane is its own draw and its own instance in the top level (the temple's glass is: shots/temple-day-tlasi.png), a lit draw that writes depth, instance mask 0x01 or
// 0x02. Every ray takes it, so the sun cannot come in through a window and the temple by day is black in the path mode. An instance of mask 0 is taken by no ray: the sun, the sky ray, the
// bounce and the specular ray pass it, untinted.
//
// THE LIVE WORDS (the lamp shadows' control file, RX_VK_RT_LAMPS_CTL; RX_VK_RT_GLASSPASS at the start):
//   glasspass=off|all|camera   off: as it is (the default). all: every instance of a window program (rt_emitters_policy.h kWindow: a flat lit pane whose colour depends on the view, glowing or
//                              not) has mask 0. camera: only while the camera is on the pane's enclosed side (the proposal below; built as rules, its probe pass is not: it acts as off)
//   glassprog=<hex>[,<hex>...] programs that are windows besides the ones the emitters found (a test: the temple's, from the log); `none` clears the list
//   glasspick=x,y              the program of the instance the eye's ray meets at that pixel (fractions of the picture, 0 to 1) is added to the glass set and its key logged (the path mode's probe finds the
//                              instance; `off` or anything out of range clears a pick not yet resolved). Picked programs are kept apart from glassprog's list: a new glassprog= does not drop them
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace mkwvk::rt_glass {

constexpr int kCensusFrames = 120;   // (`glasscensus=1`: the frames the census collects)
constexpr int kTrialWindow = 120;    // (`glasspanes=2`: the frames over which a geometry has no caster copy to be camera-only)
constexpr int kCensusLines = 24;     // (the groups the census lists)
enum class Mode : uint8_t { kOff, kAll, kCamera };
inline Mode mode_from(const char* text) {
    if (!text) return Mode::kOff;
    if (!std::strcmp(text, "all")) return Mode::kAll;
    if (!std::strcmp(text, "camera")) return Mode::kCamera;
    return Mode::kOff;   // ("off", unset, or anything else)
}
inline const char* mode_name(Mode m) { return m == Mode::kAll ? "all" : m == Mode::kCamera ? "camera (not built: acts as off)" : "off"; }
/// Whether instances of window programs are taken out of the rays under a mode: `all` only (`camera` is the proposal, its probe pass is not built)
inline bool passes_under(Mode m) { return m == Mode::kAll; }

/// The words of the file that are the glass's
struct Live {
    Mode mode = Mode::kOff;
    std::vector<uint64_t> extra;   // (`glassprog=`)
    float pick_x = -1.0f, pick_y = -1.0f;   // (`glasspick=x,y`: -1 none)
    int census = 0;                         // (`glasscensus=<frames>`: the camera-only static instances listed for that many frames (1: 120), then once; 0 off)
    int panes = -1;                         // (`glasspanes=0|1|2`, the emitters' word, read here for the trial: 2 adds every camera-only static instance to the glass set, 3 the lit draws the intake holds no ordinary instance of; -1 not asked)
    bool operator==(const Live& o) const { return mode == o.mode && extra == o.extra && pick_x == o.pick_x && pick_y == o.pick_y && census == o.census && panes == o.panes; }
};
inline std::vector<uint64_t> programs_from(const char* text) {
    std::vector<uint64_t> out;
    for (const char* q = text; q && *q;) {
        char* end;
        const uint64_t v = std::strtoull(q, &end, 16);
        if (end == q) break;
        out.push_back(v);
        q = *end == ',' ? end + 1 : end;
    }
    return out;
}
/// One word: true when it is one of the glass's
inline bool apply_word(const char* word, Live& live) {
    if (!std::strncmp(word, "glasspass=", 10)) return live.mode = mode_from(word + 10), true;
    if (!std::strncmp(word, "glassprog=", 10)) return live.extra = programs_from(word + 10), true;
    if (!std::strncmp(word, "glasscensus=", 12)) {
        const int v = std::atoi(word + 12);
        return live.census = v <= 0 ? 0 : v == 1 ? kCensusFrames : v > 6000 ? 6000 : v, true;
    }
    if (!std::strncmp(word, "glasspanes=", 11)) return live.panes = std::atoi(word + 11) < 0 ? 0 : std::atoi(word + 11) > 3 ? 3 : std::atoi(word + 11), true;
    if (!std::strncmp(word, "glasspick=", 10)) {
        float xy[2]{-1.0f, -1.0f};
        if (std::sscanf(word + 10, "%f,%f", &xy[0], &xy[1]) == 2 && xy[0] >= 0.0f && xy[0] <= 1.0f && xy[1] >= 0.0f && xy[1] <= 1.0f) live.pick_x = xy[0], live.pick_y = xy[1];
        else live.pick_x = live.pick_y = -1.0f;
        return true;
    }
    return false;
}
/// The file's whole text (blank-separated words): whether anything of the glass's changed
inline bool apply_text(const std::string& text, Live& live) {
    const Live before = live;
    const std::string gaps = std::string(" ") + static_cast<char>(13) + static_cast<char>(10) + static_cast<char>(9);
    for (size_t at = text.find_first_not_of(gaps); at != std::string::npos;) {
        const size_t end = text.find_first_of(gaps, at);
        apply_word(text.substr(at, end == std::string::npos ? std::string::npos : end - at).c_str(), live);
        at = end == std::string::npos ? end : text.find_first_not_of(gaps, end);
    }
    return !(live == before);
}

// ---- the camera rule (a proposal; these are its rules, the probe pass that would measure the distances is not built) ------------------------------------------------------------------
// A pane must be either PASSED (an opening: the light behind it is the sky and the sun) or HIT (a lit window seen from the street: the glow is the surface). It is an opening only while the
// camera is on its ENCLOSED side. Which side is enclosed is decided once per pane, from two rays from its centre, 0.1 m off the plane, along +normal and -normal, each at most kProbeLength
// long against everything but window glass: the first hit's distance, or infinity for a miss.
constexpr float kProbeLength = 120.0f;   // (metres: a ray that goes this far is the open side)
constexpr float kNearMax = 60.0f;        // (a side whose ray meets something within this is enclosed when the other is open)
constexpr float kRatio = 3.0f;           // (when both meet something: the nearer is enclosed if the other is at least this times as far)
enum class Side : uint8_t { kUndecided, kPlus, kMinus };
inline Side enclosed_side(float d_plus, float d_minus) {
    const auto open = [](float d) { return !(d <= kProbeLength) || !std::isfinite(d); };   // (a miss, or past the probe)
    const bool plus_open = open(d_plus), minus_open = open(d_minus);
    if (plus_open && minus_open) return Side::kUndecided;   // (nothing either side: not an opening to anything)
    if (plus_open) return d_minus <= kNearMax ? Side::kMinus : Side::kUndecided;
    if (minus_open) return d_plus <= kNearMax ? Side::kPlus : Side::kUndecided;
    if (d_minus * kRatio <= d_plus) return Side::kMinus;
    if (d_plus * kRatio <= d_minus) return Side::kPlus;
    return Side::kUndecided;   // (a street between houses and a room behind the glass look alike: both near, not 3 times apart)
}
/// The side of the pane's plane the camera is on
inline Side camera_side(const float centre[3], const float normal[3], const float eye[3]) {
    const float d = (eye[0] - centre[0]) * normal[0] + (eye[1] - centre[1]) * normal[1] + (eye[2] - centre[2]) * normal[2];
    return d > 0.0f ? Side::kPlus : Side::kMinus;
}
/// Whether a pane is an opening now: its enclosed side is known and the camera is on it. Undecided stays opaque
inline bool is_opening(Side enclosed, Side camera) { return enclosed != Side::kUndecided && enclosed == camera; }

}  // namespace mkwvk::rt_glass
