// The path-traced mode's pure rules (vk_rt_path.cpp, shaders/rt_pt.comp, rt_pt_median.comp, rt_pt_luma.comp, docs/ray-tracing.md, Path-traced mode; design: work/rt/research/design-path-traced-mode.md).
// Ours, not #727's. Nothing of Vulkan here, so that tests/test_rt_pt.py can build and run them without the game. The shaders have the same arithmetic written the same way.
//
// RX_VK_RT bit 64 turns the mode on; RX_VK_RT_PT chooses what it does: `probe` (P0: measurements only: the coverage of the guides by pixel, the factor between the game's light values and the
// picture's, whether the fog is in the lit shaders or in the composite, the environment cube, views to take pictures of) or `sun` (P1: the first picture: primary visibility from the guides, the
// sun with a shadow ray, the sky, accumulated while the camera stands, shown in place of the game's lighting for the covered pixels at the fog's composite). Unset with the bit: `probe` (the picture is `sun`).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "rt_guide_policy.h"

namespace mkwvk::rt_pt {

constexpr int kBit = 64;   // (RX_VK_RT: the path-traced mode)

enum class Mode : uint8_t { kOff, kProbe, kSun };
/// RX_VK_RT_PT: probe, sun; off / 0 turn it off; unset or anything else: the measurements (probe)
inline Mode mode_from(const char* text) {
    if (text && (!std::strcmp(text, "sun") || !std::strcmp(text, "1"))) return Mode::kSun;
    if (text && (!std::strcmp(text, "off") || !std::strcmp(text, "0"))) return Mode::kOff;
    return Mode::kProbe;
}
inline const char* mode_name(Mode m) { return m == Mode::kProbe ? "probe" : m == Mode::kSun ? "sun" : "off"; }

/// The views (written over the scene's colour for the covered pixels; the game's exposure and tone map run over them: the values are raised to 2.2 first, as the guide views are)
enum class View : uint8_t { kNone, kCover, kRatio, kAlbedoSun, kSky, kVisible };
inline View view_from(const char* name) {
    static const char* const names[] = {"none", "cover", "ratio", "albedosun", "sky", "visible"};
    if (name)
        for (int i = 0; i < 6; i++)
            if (!std::strcmp(name, names[i])) return static_cast<View>(i);
    return View::kNone;
}

// ---- the live words (RX_VK_RT_PT_CTL, read once a frame; the same names are the environment's at the start: RX_VK_RT_PT_<WORD>) ----------------------------------------------------------
struct Live {
    Mode mode = Mode::kProbe;
    View view = View::kNone;
    float sun = 1.0f;          // (the sun's gain, on top of the factor)
    float sky = 1.0f;          // (the sky's gain)
    float factor = 0.0f;       // (the game's light values to the picture's units: 0 the measured one, else this)
    float calpct = 0.25f;      // (the share of the sunlit pixels' ratios that lies below the factor the mode uses: the pixels hold the ambient and the highlights too, so the ratio's median is high)
    float sky_level = 2.0f;    // (the cube's level the sky is sampled at)
    float sky_color[3] = {0.0f, 0.0f, 0.0f};   // (the sky's radiance where the cube cannot be had and the game's ambient colour is no use; 0: the game's ambient colour)
    float cone_deg = 0.27f;    // (the sun's disc, half angle)
    int cap = 1024;            // (the accumulation's longest memory, frames)
    int settle = 2;            // (frames the camera must have stood before the picture shows)
    int log_frames = 60;       // (frames a line is logged every frame for, from the first the mode runs)
    bool reset = false;        // (a request: the accumulation restarts once)
};
/// Whole-line word parser shared by the environment and the control file: name=value
inline bool live_word(Live& l, const char* w) {
    const auto value = [&](const char* name) -> const char* {
        const size_t n = std::strlen(name);
        return !std::strncmp(w, name, n) && w[n] == '=' ? w + n + 1 : nullptr;
    };
    const auto num = [](const char* v, float lo, float hi, float otherwise) {
        const double d = std::atof(v);
        return d >= lo && d <= hi ? static_cast<float>(d) : otherwise;
    };
    const char* v;
    if (!std::strcmp(w, "probe")) l.mode = Mode::kProbe;
    else if (!std::strcmp(w, "sun")) l.mode = Mode::kSun;
    else if (!std::strcmp(w, "off")) l.mode = Mode::kOff;
    else if (!std::strcmp(w, "reset")) l.reset = true;
    else if ((v = value("view"))) l.view = view_from(v);
    else if ((v = value("sungain"))) l.sun = num(v, 0.0f, 1000.0f, l.sun);
    else if ((v = value("sky"))) l.sky = num(v, 0.0f, 1000.0f, l.sky);
    else if ((v = value("factor"))) l.factor = num(v, 0.0f, 1e6f, l.factor);
    else if ((v = value("calpct"))) l.calpct = num(v, 0.0f, 1.0f, l.calpct);
    else if ((v = value("skylevel"))) l.sky_level = num(v, 0.0f, 8.0f, l.sky_level);
    else if ((v = value("skycolor"))) {
        float c[3];
        if (std::sscanf(v, "%f,%f,%f", &c[0], &c[1], &c[2]) == 3) std::memcpy(l.sky_color, c, sizeof c);
    } else if ((v = value("cone"))) l.cone_deg = num(v, 0.0f, 10.0f, l.cone_deg);
    else if ((v = value("cap"))) l.cap = std::min(std::max(std::atoi(v), 1), 65535);
    else if ((v = value("settle"))) l.settle = std::min(std::max(std::atoi(v), 0), 600);
    else if ((v = value("log"))) l.log_frames = std::min(std::max(std::atoi(v), 0), 100000);
    else return false;
    return true;
}
/// The environment: RX_VK_RT_PT (the mode), and RX_VK_RT_PT_VIEW, _SUN, _SKY, _FACTOR, _CALPCT, _SKYLEVEL, _CONE, _CAP, _SETTLE, _LOG
inline Live live_from_env() {
    Live l;
    l.mode = mode_from(std::getenv("RX_VK_RT_PT"));
    const struct { const char* env; const char* word; } map[] = {{"RX_VK_RT_PT_VIEW", "view"},       {"RX_VK_RT_PT_SUNGAIN", "sungain"},   {"RX_VK_RT_PT_SKY", "sky"},   {"RX_VK_RT_PT_FACTOR", "factor"},
                                                                  {"RX_VK_RT_PT_CALPCT", "calpct"},   {"RX_VK_RT_PT_SKYLEVEL", "skylevel"}, {"RX_VK_RT_PT_CONE", "cone"}, {"RX_VK_RT_PT_CAP", "cap"},
                                                                  {"RX_VK_RT_PT_SETTLE", "settle"},   {"RX_VK_RT_PT_LOG", "log"},       {"RX_VK_RT_PT_SKYCOLOR", "skycolor"}};
    for (const auto& m : map) {
        const char* e = std::getenv(m.env);
        if (!e || !*e) continue;
        char word[96];
        std::snprintf(word, sizeof word, "%s=%s", m.word, e);
        live_word(l, word);
    }
    return l;
}

// ---- the calibration's histogram ---------------------------------------------------------------------------------------------------------------------------------------------------------
/// For each pixel with a full guide, lit by the sun (N.L > kLitMin, not shadowed): the ratio of the game's lit colour's luminance to the luminance of albedo * sun colour * N.L / pi (the sun
/// term of the game's own lit shader, in the light block's units): a histogram of log2(ratio), kBins bins of kStep from kLo, one histogram for each class of guide
constexpr int kBins = 96, kClasses = 4;
constexpr float kLo = -16.0f, kStep = 0.25f, kLitMin = 0.3f;
inline int bin_of(float ratio) { return std::min(std::max(static_cast<int>(std::floor((std::log2(ratio) - kLo) / kStep)), 0), kBins - 1); }
inline float ratio_of_bin(int bin) { return std::exp2(kLo + (static_cast<float>(bin) + 0.5f) * kStep); }
/// The ratio at the quantile q of a histogram (0 when it is empty)
inline float quantile(const uint32_t* hist, float q, uint64_t* total_out = nullptr) {
    uint64_t total = 0;
    for (int i = 0; i < kBins; i++) total += hist[i];
    if (total_out) *total_out = total;
    if (!total) return 0.0f;
    const double want = std::min(std::max(static_cast<double>(q), 0.0), 1.0) * static_cast<double>(total);
    uint64_t sum = 0;
    for (int i = 0; i < kBins; i++) {
        sum += hist[i];
        if (static_cast<double>(sum) >= want && hist[i]) return ratio_of_bin(i);
    }
    return ratio_of_bin(kBins - 1);
}
/// The class a guide's flags fall in for the histograms: 0 F0 the constant and the channel order proven, 1 the order a guess, 2 a material's F0 read, 3 a material's F0 not found (-1: not a full guide)
inline int class_of_flags(uint32_t flags) {
    switch (rt_guide::cover_of(flags, false)) {
    case rt_guide::kCoverFull: return 0;
    case rt_guide::kCoverFullGuess: return 1;
    case rt_guide::kCoverFullMaterial: return 2;
    case rt_guide::kCoverFullApprox: return 3;
    default: return -1;
    }
}
/// The factor the pass keeps: the new one taken in by an exponential average (in the logarithm), where there are at least kMinPixels sunlit pixels; else the old one
constexpr uint32_t kMinPixels = 2000;
constexpr float kAverage = 0.9f;
inline float smoothed(float old_factor, float measured, uint64_t pixels) {
    if (pixels < kMinPixels || !(measured > 0.0f)) return old_factor;
    if (!(old_factor > 0.0f)) return measured;
    return std::exp2(kAverage * std::log2(old_factor) + (1.0f - kAverage) * std::log2(measured));
}

// ---- the camera, and what resets the accumulation -------------------------------------------------------------------------------------------------------------------------------------
/// The camera as the mode keeps it (without the jitter: the view matrix, the eye, the projection's two scales)
struct Camera {
    float view[16]{}, eye[3]{}, scale[2]{};
    float sun[3]{}, sun_colour[3]{};
    uint32_t width = 0, height = 0;
};
enum class Reset : uint8_t { kNone, kFirst, kCamera, kSun, kSize, kAsked };
inline const char* reset_name(Reset r) {
    static const char* const t[] = {"none", "first frame", "camera moved", "sun changed", "size changed", "asked"};
    return t[static_cast<int>(r)];
}
inline bool same(float a, float b, float tol) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }
/// Why the accumulation restarts between two frames (kNone: it goes on). The jitter is not in the view matrix, so a camera that stands is the same to within a float's rounding
inline Reset reset_between(const Camera& was, const Camera& now, bool asked) {
    if (asked) return Reset::kAsked;
    if (was.width != now.width || was.height != now.height) return Reset::kSize;
    for (int i = 0; i < 16; i++)
        if (!same(was.view[i], now.view[i], 1e-5f)) return Reset::kCamera;
    for (int i = 0; i < 3; i++)
        if (!same(was.eye[i], now.eye[i], 1e-5f)) return Reset::kCamera;
    for (int i = 0; i < 2; i++)
        if (!same(was.scale[i], now.scale[i], 1e-5f)) return Reset::kCamera;
    for (int i = 0; i < 3; i++)
        if (!same(was.sun[i], now.sun[i], 1e-4f) || !same(was.sun_colour[i], now.sun_colour[i], 1e-3f)) return Reset::kSun;
    return Reset::kNone;
}
/// The picture shows once the camera has stood `settle` frames (the frames since a reset, counting from 0)
inline bool shows(uint32_t frames_since_reset, int settle) { return static_cast<int>(frames_since_reset) >= settle; }
/// The accumulation's step for the frame that is the n-th (n counts from 1) with the memory held at cap: mean += (x - mean) * step
inline float step_of(uint32_t n, uint32_t cap) { return 1.0f / static_cast<float>(std::min(std::max(n, 1u), std::max(cap, 1u))); }

// ---- the counters' words (a slot a frame, read five frames later) ------------------------------------------------------------------------------------------------------------------------
constexpr uint32_t kSlots = 8, kReadBehind = 5;
enum : uint32_t {
    kCntPixels = 0,   // (all the pixels of the pass)
    kCntSky,          // (depth 1)
    kCntNone,         // (a lit pixel with no guide)
    kCntShading,      // (normal and roughness only)
    kCntFull,         // (every guide: the four classes below add up to it)
    kCntClass0, kCntClass1, kCntClass2, kCntClass3,   // (full, by class_of_flags)
    kCntLit,          // (full guide, sunlit, unshadowed, N.L over kLitMin: the calibration's pixels)
    kCntShadowed,     // (full guide, N.L over kLitMin, the sun's ray blocked)
    kCntWritten,      // (pixels the picture was written to)
    kCntPaths,        // (rays traced: the sun's and the sky's)
    kCntSkyHit,       // (the sky ray met something: the sky is not seen there)
    kCntFogBefore = 16, kCntFogBeforeN = 17, kCntFogAfter = 18, kCntFogAfterN = 19,   // (the scene's colour's luminance over the opaque world, before and after the fog's composite, x 8, and the pixels)
    kHistAt = 32,     // (kClasses x kBins words)
    kCntWords = 512,
};
static_assert(kHistAt + kClasses * kBins <= kCntWords, "the histograms fit");
/// The luminance sums are fixed point: the group's sum times kLumaScale, a pixel's luminance held at kLumaMax
constexpr float kLumaScale = 8.0f, kLumaMax = 16.0f;

struct Counts {
    uint32_t w[kCntWords]{};
};
/// The log's text for the quantiles of a histogram: p10 p25 p50 p75 p90 and the pixels
inline std::string quantiles_text(const uint32_t* hist) {
    uint64_t n = 0;
    const float p50 = quantile(hist, 0.5f, &n);
    char buf[160];
    std::snprintf(buf, sizeof buf, "%llu px: %.3g / %.3g / %.3g / %.3g / %.3g", static_cast<unsigned long long>(n), static_cast<double>(quantile(hist, 0.1f)), static_cast<double>(quantile(hist, 0.25f)),
                  static_cast<double>(p50), static_cast<double>(quantile(hist, 0.75f)), static_cast<double>(quantile(hist, 0.9f)));
    return buf;
}
/// All the classes' histograms added
inline void add_classes(const Counts& c, uint32_t* total) {
    for (int b = 0; b < kBins; b++) {
        uint32_t s = 0;
        for (int k = 0; k < kClasses; k++) s += c.w[kHistAt + k * kBins + b];
        total[b] = s;
    }
}

struct Snapshot {
    uint64_t frame = 0, frames_run = 0;
    Mode mode = Mode::kSun;
    uint32_t width = 0, height = 0;
    float factor_used = 0.0f;   // (the factor the pass used: the measured one, or the knob's)
    bool factor_knob = false;
    uint32_t accumulated = 0, cap = 0;   // (the frames of the accumulation now)
    uint32_t resets[6]{};                // (by Reset)
    uint32_t held = 0;                   // (frames the picture was held back: the camera moved, or was not settled)
    bool cube = false;
    const char* cube_why = "";
    float sun_colour[3]{}, decode[2]{}, ambient[3]{};
    bool sun_known = false;
};
inline std::string status_line(const Snapshot& s, const Counts& c) {
    char buf[1800];
    const uint64_t pixels = c.w[kCntPixels];
    const auto pct = [&](uint32_t n) { return pixels ? 100.0 * static_cast<double>(n) / static_cast<double>(pixels) : 0.0; };
    uint32_t total[kBins];
    add_classes(c, total);
    const double fog_before = c.w[kCntFogBeforeN] ? static_cast<double>(c.w[kCntFogBefore]) / kLumaScale / c.w[kCntFogBeforeN] : 0.0;
    const double fog_after = c.w[kCntFogAfterN] ? static_cast<double>(c.w[kCntFogAfter]) / kLumaScale / c.w[kCntFogAfterN] : 0.0;
    std::snprintf(buf, sizeof buf,
                  "vk: rt path: %s, %ux%u, frame %llu (the pass has run %llu frames); pixels %llu: %.1f %% sky, %.1f %% lit with no guide, %.1f %% normal and roughness only, %.1f %% full guides "
                  "(%.1f %% F0 0.04 and the channel order proven, %.1f %% order a guess, %.1f %% a material's F0, %.1f %% a material's F0 not found); sun %s (colour %.4g %.4g %.4g), cube %s%s, decode s %.4g k %.4g; "
                  "calibration: %u sunlit unshadowed full-guide pixels (%u shadowed), ratio game/predicted p10 p25 p50 p75 p90 %s; all classes; class 0: %s, 1: %s, 2: %s, 3: %s; factor used %.4g (%s); "
                  "fog: the opaque world's mean luminance %.5g before the composite, %.5g after (ratio %.4f over %u / %u pixels); "
                  "picture: %u pixels written, %u rays, %u sky rays met a surface, accumulated %u of at most %u frames, %u frames held back; resets: first %u, camera %u, sun %u, size %u, asked %u",
                  mode_name(s.mode), s.width, s.height, static_cast<unsigned long long>(s.frame), static_cast<unsigned long long>(s.frames_run), static_cast<unsigned long long>(pixels), pct(c.w[kCntSky]),
                  pct(c.w[kCntNone]), pct(c.w[kCntShading]), pct(c.w[kCntFull]), pct(c.w[kCntClass0]), pct(c.w[kCntClass1]), pct(c.w[kCntClass2]), pct(c.w[kCntClass3]), s.sun_known ? "read" : "NOT READ",
                  static_cast<double>(s.sun_colour[0]), static_cast<double>(s.sun_colour[1]), static_cast<double>(s.sun_colour[2]), s.cube ? "found" : "not found", s.cube ? "" : s.cube_why,
                  static_cast<double>(s.decode[0]), static_cast<double>(s.decode[1]), c.w[kCntLit], c.w[kCntShadowed], quantiles_text(total).c_str(), quantiles_text(c.w + kHistAt).c_str(),
                  quantiles_text(c.w + kHistAt + kBins).c_str(), quantiles_text(c.w + kHistAt + 2 * kBins).c_str(), quantiles_text(c.w + kHistAt + 3 * kBins).c_str(), static_cast<double>(s.factor_used),
                  s.factor_knob ? "the knob" : "measured", fog_before, fog_after, fog_before > 0.0 ? fog_after / fog_before : 0.0, c.w[kCntFogAfterN], c.w[kCntFogBeforeN], c.w[kCntWritten], c.w[kCntPaths],
                  c.w[kCntSkyHit], s.accumulated, s.cap, s.held, s.resets[1], s.resets[2], s.resets[3], s.resets[4], s.resets[5]);
    return buf;
}

}  // namespace mkwvk::rt_pt
