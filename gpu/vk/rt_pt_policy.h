// The path-traced mode's pure rules (vk_rt_path.cpp, shaders/rt_pt.comp, rt_pt_median.comp, rt_pt_luma.comp, docs/ray-tracing.md, Path-traced mode; design: work/rt/research/design-path-traced-mode.md).
// Ours, not #727's. Nothing of Vulkan here, so that tests/test_rt_pt.py can build and run them without the game. The shaders have the same arithmetic written the same way.
//
// RX_VK_RT bit 64 turns the mode on; RX_VK_RT_PT chooses what it does: `probe` (P0: measurements only: the coverage of the guides by pixel, the factor between the game's light values and the
// picture's, whether the fog is in the lit shaders or in the composite, the environment cube, views to take pictures of) or `sun` (P1: the first picture: primary visibility from the guides, the
// sun with a shadow ray, the sky, accumulated while the camera stands, shown in place of the game's lighting for the covered pixels at the fog's composite). Unset with the bit: `sun`.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "rt_guide_policy.h"

namespace mkwvk::rt_pt {

constexpr int kBit = 64;   // (RX_VK_RT: the path-traced mode)

enum class Mode : uint8_t { kOff, kProbe, kSun };
/// RX_VK_RT_PT: probe, sun; off / 0 turn it off; unset or anything else: the picture (sun)
inline Mode mode_from(const char* text) {
    if (text && !std::strcmp(text, "probe")) return Mode::kProbe;
    if (text && (!std::strcmp(text, "off") || !std::strcmp(text, "0"))) return Mode::kOff;
    return Mode::kSun;
}
inline const char* mode_name(Mode m) { return m == Mode::kProbe ? "probe" : m == Mode::kSun ? "sun" : "off"; }

/// The views (written over the scene's colour for the covered pixels; the game's exposure and tone map run over them: the values are raised to 2.2 first, as the guide views are)
enum class View : uint8_t { kNone, kCover, kRatio, kAlbedoSun, kSky, kVisible, kDiffuse, kSpecular, kDistance, kSpecAlbedo, kDiffAlbedo, kMotion, kHistory, kValid, kFilteredDiffuse, kFilteredSpecular };   // (the last four are the denoiser's: rt_pd_policy.h view_of)
inline constexpr int kViews = 16;
inline View view_from(const char* name) {
    static const char* const names[] = {"none", "cover", "ratio", "albedosun", "sky", "visible", "diffuse", "specular", "distance", "specalbedo", "diffalbedo", "motion", "history", "valid", "fdiffuse", "fspecular"};
    if (name)
        for (int i = 0; i < kViews; i++)
            if (!std::strcmp(name, names[i])) return static_cast<View>(i);
    return View::kNone;
}

// ---- the accumulation image: kPlanes planes of the scene's width side by side (x + plane * width) ------------------------------------------------------------------------------------
// The signals a denoiser takes (P5): this frame's samples, not accumulated, in the planes kPlaneDiffuse and kPlaneSpecular: the diffuse irradiance (the albedo taken out: radiance = albedo * it), the specular light
// divided by the specular albedo (the split-sum fit of the BRDF's integral, F0 A + B), each with its hit distance in the alpha (metres; kNoHit where the ray met nothing or there was none). With the guides'
// albedo and normal and roughness and the depth they are the inputs of a denoiser (NRD's, DLSS-RR's, FSR Ray Regeneration's).
inline constexpr int kPlaneColour = 0, kPlaneSurface = 1, kPlaneFlags = 2, kPlaneDiffuse = 3, kPlaneSpecular = 4, kPlaneStampB = 5, kPlanes = 6;   // (the surface stamps, kPlaneSurface and kPlaneStampB, alternate with the frame: this frame's in one, the frame before's in the other)
inline constexpr float kNoHit = 1000.0f;

// ---- the live words (RX_VK_RT_PT_CTL, read once a frame; the same names are the environment's at the start: RX_VK_RT_PT_<WORD>) ----------------------------------------------------------
struct Live {
    Mode mode = Mode::kSun;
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
    // P2: the lights
    bool lights = true;        // (the grid's lights and the game's lamps, by a reservoir with a shadow ray)
    int cands = 4;             // (the reservoir's candidates, 1..8)
    float light_gain = 1.0f;   // (the lights' gain, on top of their units)
    // P3: the bounce
    bool bounce = true;        // (the sky term's ray, where it meets a surface, brings that surface's light)
    float bounce_gain = 1.0f;  // (the bounce's gain)
    float bounce_ambient = 0.0f;   // (the share of the sky's ambient a bounce hit has besides the sun and the lights: 0 none)
    int hit = 1;               // (the hit's colour from the game's textures: 0 off, 1 on, 2 on without the one-texture guess; needs RX_VK_RT_HIT=1)
    int hit_steps = 128;
    float hit_lod = 0.0f;
    // P4: the further bounces and the specular ray
    int depth = 3;             // (the bounces a path may have: 1 is P3's one; 2 and more by a Russian roulette)
    float rr_min = 0.1f;       // (the Russian roulette's least chance of a path going on, 0.02..1)
    bool spec = true;          // (one ray for the highlight's sky and surfaces on the smooth surfaces)
    float spec_rough = 0.4f;   // (the roughness below which a surface gets that ray)
    // the per-pixel reset: a pixel whose surface changed against the accumulated one starts again
    bool movers = true;        // (on: a pixel whose distance, normal or albedo changed restarts; its neighbours and a pixel whose game colour changed keep a short history)
    int move_keep = 8;         // (frames a neighbour of a mover, or a pixel whose game colour changed, keeps at most)
    float move_luma = 0.35f;   // (the change of the game's own lit luma, as a share, that shortens a pixel's history)
    float move_dist = 0.01f;   // (the change of the distance to the eye, as a share, that is another surface)
    float motion_dist = 0.03f; // (D0: the distance's tolerance, as a share, where a pixel is looked for in the frame before: a slanted surface changes within a texel)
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
    else if ((v = value("lights"))) l.lights = std::atoi(v) != 0;
    else if ((v = value("cands"))) l.cands = std::min(std::max(std::atoi(v), 1), 8);
    else if ((v = value("lightgain"))) l.light_gain = num(v, 0.0f, 1000.0f, l.light_gain);
    else if ((v = value("bounce"))) l.bounce = std::atoi(v) != 0;
    else if ((v = value("bouncegain"))) l.bounce_gain = num(v, 0.0f, 1000.0f, l.bounce_gain);
    else if ((v = value("bounceamb"))) l.bounce_ambient = num(v, 0.0f, 100.0f, l.bounce_ambient);
    else if ((v = value("hit"))) l.hit = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("hitsteps"))) l.hit_steps = std::min(std::max(std::atoi(v), 0), 128);
    else if ((v = value("hitlod"))) l.hit_lod = num(v, -4.0f, 8.0f, l.hit_lod);
    else if ((v = value("depth"))) l.depth = std::min(std::max(std::atoi(v), 1), 8);
    else if ((v = value("rrmin"))) l.rr_min = num(v, 0.02f, 1.0f, l.rr_min);
    else if ((v = value("spec"))) l.spec = std::atoi(v) != 0;
    else if ((v = value("specrough"))) l.spec_rough = num(v, 0.0f, 1.0f, l.spec_rough);
    else if ((v = value("movers"))) l.movers = std::atoi(v) != 0;
    else if ((v = value("movekeep"))) l.move_keep = std::min(std::max(std::atoi(v), 1), 1024);
    else if ((v = value("moveluma"))) l.move_luma = num(v, 0.01f, 100.0f, l.move_luma);
    else if ((v = value("motiondist"))) l.motion_dist = num(v, 0.0001f, 1.0f, l.motion_dist);
    else if ((v = value("movedist"))) l.move_dist = num(v, 0.0001f, 1.0f, l.move_dist);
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
                                                                  {"RX_VK_RT_PT_SETTLE", "settle"},   {"RX_VK_RT_PT_LOG", "log"},       {"RX_VK_RT_PT_SKYCOLOR", "skycolor"},
                                                                  {"RX_VK_RT_PT_LIGHTS", "lights"},   {"RX_VK_RT_PT_CANDS", "cands"}, {"RX_VK_RT_PT_LIGHTGAIN", "lightgain"}, {"RX_VK_RT_PT_BOUNCE", "bounce"},
                                                                  {"RX_VK_RT_PT_BOUNCEGAIN", "bouncegain"}, {"RX_VK_RT_PT_BOUNCEAMB", "bounceamb"}, {"RX_VK_RT_PT_HIT", "hit"},
                                                                  {"RX_VK_RT_PT_DEPTH", "depth"}, {"RX_VK_RT_PT_RRMIN", "rrmin"}, {"RX_VK_RT_PT_SPEC", "spec"}, {"RX_VK_RT_PT_SPECROUGH", "specrough"},
                                                                  {"RX_VK_RT_PT_MOVERS", "movers"}, {"RX_VK_RT_PT_MOVEKEEP", "movekeep"}, {"RX_VK_RT_PT_MOVELUMA", "moveluma"}, {"RX_VK_RT_PT_MOVEDIST", "movedist"}, {"RX_VK_RT_PT_MOTIONDIST", "motiondist"}};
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
    uint32_t lights = 0;   // (a signature of the lights: the game's lamps, the grid's lights)
};
enum class Reset : uint8_t { kNone, kFirst, kCamera, kSun, kSize, kAsked, kLights };
inline const char* reset_name(Reset r) {
    static const char* const t[] = {"none", "first frame", "camera moved", "sun changed", "size changed", "asked", "lights changed"};
    return t[static_cast<int>(r)];
}
inline bool same(float a, float b, float tol) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }
/// Whether the camera moved between two frames (the view, the eye, the projection's scales, as reset_between tells it)
inline bool camera_moved(const Camera& was, const Camera& now) {
    for (int i = 0; i < 16; i++)
        if (!same(was.view[i], now.view[i], 1e-5f)) return true;
    for (int i = 0; i < 3; i++)
        if (!same(was.eye[i], now.eye[i], 1e-5f)) return true;
    for (int i = 0; i < 2; i++)
        if (!same(was.scale[i], now.scale[i], 1e-5f)) return true;
    return false;
}
/// Why the accumulation restarts between two frames (kNone: it goes on). The jitter is not in the view matrix, so a camera that stands is the same to within a float's rounding
/// (camera_counts false: a camera that moved is no reason, the history is carried through the motion: D1)
inline Reset reset_between(const Camera& was, const Camera& now, bool asked, bool camera_counts = true) {
    if (asked) return Reset::kAsked;
    if (was.width != now.width || was.height != now.height) return Reset::kSize;
    if (camera_counts && camera_moved(was, now)) return Reset::kCamera;
    for (int i = 0; i < 3; i++)
        if (!same(was.sun[i], now.sun[i], 1e-4f) || !same(was.sun_colour[i], now.sun_colour[i], 1e-3f)) return Reset::kSun;
    if (was.lights != now.lights) return Reset::kLights;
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
    kCntPaths,        // (rays traced: the sun's, the sky's and the lights' of the surface, the further bounces' and the specular rays; the bounce hits' sun and light rays are counted apart)
    kCntSkyHit,       // (the sky ray met something: the sky is not seen there)
    kCntFar3, kCntFar4,   // (depth over 0.999, over 0.9999: far pixels, where the sky's own pixels may be, though their depth is not 1)
    kCntLightRays = 20,   // (P2: the reservoir's shadow rays)
    kCntLightPicks,       // (pixels that had a light kept)
    kCntLightNone,        // (pixels with candidates and none that reaches them)
    kCntEmissive,         // (pixels on an emitter's own surface: the game's colour stays)
    kCntBounceHit,        // (P3: bounce rays that met a surface and were shaded)
    kCntBounceSun,        // (their sun rays)
    kCntBounceLight,      // (their reservoir rays)
    kCntGameLuma = 27, kCntGameN = 28,   // (the game's own lit colour's luminance summed over the covered pixels, x 8, and their number: the game's colour must not change with the mode)
    kCntHitRecord = 29, kCntHitTexture = 30, kCntHitMean = 31,   // (hits by where the colour came from: a residual, a texture, the instance's mean albedo)
    kCntFogBefore = 16, kCntFogBeforeN = 17, kCntFogAfter = 18, kCntFogAfterN = 19,   // (the scene's colour's luminance over the opaque world, before and after the fog's composite, x 8, and the pixels)
    kHistAt = 32,     // (kClasses x kBins words)
    kAmbHistAt = kHistAt + kClasses * kBins,   // (kBins words: on pixels the sun does not light, log2 of the game's lit luminance over the guide's albedo luminance: the irradiance over pi the game's ambient implies, in the picture's units)
    kCubeHistAt = kAmbHistAt + kBins,          // (kBins words: on the same pixels, log2 of the cube's luminance along the normal at the blurriest level, decoded: what the sky gives a lit program's diffuse lookup)
    kCntMoved = kCubeHistAt + kBins,           // (the per-pixel reset: pixels whose distance, normal or albedo changed against the accumulated ones: restarted)
    kCntNear,                                  // (pixels next to one that restarted a frame before: their history cut short)
    kCntLumaShort,                             // (pixels whose game colour's luminance changed: their history cut short)
    kCntBounceMore,                            // (P4: rays of the second bounce on that met a surface)
    kCntRouletteKilled,                        // (paths a Russian roulette ended)
    kCntRouletteKept,                          // (paths it let go on: each of them a ray)
    kCntSpecRays,                              // (the specular rays, on the smooth surfaces)
    kCntSpecMet,                               // (of them, those that met a surface: the rest met the sky)
    kCntDiffDist,                              // (P5: the diffuse sky ray's hit distances summed, in centimetres; their number is kCntSkyHit)
    kCntSpecDist,                              // (the specular rays' hit distances summed, in centimetres; their number is kCntSpecMet)
    kCntMotionOn,                              // (D0: covered pixels whose place in the frame before is on the screen)
    kCntMotionOk,                              // (of them, those whose surface there is the same: distance, normal and albedo within the tolerances)
    kCntMotionMoved,                           // (of them, those that moved by more than half a texel)
    kCntMotionShift,                           // (the moved ones' shift, in 1/16 texels, summed)
    kCntPdCovered,                             // (D1: pixels the denoiser had, the covered ones)
    kCntPdReused,                              // (of them, those whose diffuse history was carried over: some tap kept)
    kCntPdSpecVirtual,                         // (specular histories found at the reflection's virtual place)
    kCntPdSpecSurface,                         // (specular histories found at the surface's own place)
    kCntPdClamped,                             // (samples cut for being far above the history's mean)
    kCntPdDiffLength,                          // (the diffuse histories' lengths summed after this frame's sample)
    kCntPdSpecLength,                          // (the specular histories')
    kCntPdSpecNone,                            // (specular histories that found nothing)
    kCntWords,
};
static_assert(kCntMoved == 608 && kCntPdCovered == 622 && kCntWords == 630 && kCntWords <= 640, "the counters' words");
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
    uint32_t resets[7]{};                // (by Reset)
    uint32_t held = 0;                   // (frames the picture was held back: the camera moved, or was not settled)
    bool cube = false;
    const char* cube_why = "";
    float sun_colour[3]{}, decode[2]{}, ambient[3]{}, ground[3]{}, ambient_scale = 0.0f;
    bool sun_known = false;
    // P2, P3
    bool lights = false;                 // (the reservoir runs)
    int cands = 0;
    uint32_t game_lamps = 0, grid_lights = 0, di_aside = 0;   // (the game's lamps in the list, the grid's lights, the frames the lantern pass stood aside)
    bool grid = false, list = false;
    bool bounce = false, hit_pipe = false, movers = false, spec = false, camera_moved = false, denoise = false;
    int dn_passes = 0;
    int depth = 1;
    const char* hit_why = "";
};
inline double mean_luma(const Counts& c, uint32_t sum_at, uint32_t n_at) { return c.w[n_at] ? static_cast<double>(c.w[sum_at]) / kLumaScale / c.w[n_at] : 0.0; }
/// The status as one text, its lines apart by newlines: the log cuts a line at about 1,030 characters, so each stays under kLineMost (the log's cut, with room). status_lines splits it
inline std::string status_line(const Snapshot& s, const Counts& c) {
    char buf[5200];
    const uint64_t pixels = c.w[kCntPixels];
    const auto pct = [&](uint32_t n) { return pixels ? 100.0 * static_cast<double>(n) / static_cast<double>(pixels) : 0.0; };
    uint32_t total[kBins];
    add_classes(c, total);
    const double fog_before = mean_luma(c, kCntFogBefore, kCntFogBeforeN), fog_after = mean_luma(c, kCntFogAfter, kCntFogAfterN);
    int at = std::snprintf(buf, sizeof buf,
                  "vk: rt path: %s, %ux%u, frame %llu (the pass has run %llu frames); pixels %llu: %.1f %% sky (depth 1; %.1f %% over 0.999, %.1f %% over 0.9999), %.1f %% lit with no guide, %.1f %% normal and roughness only, %.1f %% full guides "
                  "(%.1f %% F0 0.04 and the channel order proven, %.1f %% order a guess, %.1f %% a material's F0, %.1f %% a material's F0 not found); sun %s (colour %.4g %.4g %.4g), cube %s%s, decode s %.4g k %.4g, "
                  "the game's hemisphere sky %.3g %.3g %.3g ground %.3g %.3g %.3g ambient scale %.4g; "
                  "\nvk: rt path: calibration: %u sunlit unshadowed full-guide pixels (%u shadowed), ratio game/predicted p10 p25 p50 p75 p90 %s; all classes; class 0: %s, 1: %s, 2: %s, 3: %s; factor used %.4g (%s); "
                  "\nvk: rt path: the game's own lit colour: mean luminance %.5g over the covered pixels (it must not change with the mode); "
                  "the game's ambient where the sun does not light: its lit luminance over the albedo's, p10 .. p90 %s, the cube's diffuse luminance along the normal %s; "
                  "fog: the opaque world's mean luminance %.5g before the composite, %.5g after (ratio %.4f over %u / %u pixels); "
                  "\nvk: rt path: picture: %u pixels written, %u rays, %u sky rays met a surface, accumulated %u of at most %u frames, %u frames held back; resets: first %u, camera %u, sun %u, size %u, asked %u, lights %u",
                  mode_name(s.mode), s.width, s.height, static_cast<unsigned long long>(s.frame), static_cast<unsigned long long>(s.frames_run), static_cast<unsigned long long>(pixels), pct(c.w[kCntSky]),
                  pct(c.w[kCntFar3]), pct(c.w[kCntFar4]), pct(c.w[kCntNone]), pct(c.w[kCntShading]), pct(c.w[kCntFull]), pct(c.w[kCntClass0]), pct(c.w[kCntClass1]), pct(c.w[kCntClass2]), pct(c.w[kCntClass3]),
                  s.sun_known ? "read" : "NOT READ", static_cast<double>(s.sun_colour[0]), static_cast<double>(s.sun_colour[1]), static_cast<double>(s.sun_colour[2]), s.cube ? "found" : "not found",
                  s.cube ? "" : s.cube_why, static_cast<double>(s.decode[0]), static_cast<double>(s.decode[1]), static_cast<double>(s.ambient[0]), static_cast<double>(s.ambient[1]), static_cast<double>(s.ambient[2]),
                  static_cast<double>(s.ground[0]), static_cast<double>(s.ground[1]), static_cast<double>(s.ground[2]), static_cast<double>(s.ambient_scale), c.w[kCntLit], c.w[kCntShadowed],
                  quantiles_text(total).c_str(), quantiles_text(c.w + kHistAt).c_str(), quantiles_text(c.w + kHistAt + kBins).c_str(), quantiles_text(c.w + kHistAt + 2 * kBins).c_str(),
                  quantiles_text(c.w + kHistAt + 3 * kBins).c_str(), static_cast<double>(s.factor_used), s.factor_knob ? "the knob" : "measured", mean_luma(c, kCntGameLuma, kCntGameN),
                  quantiles_text(c.w + kAmbHistAt).c_str(), quantiles_text(c.w + kCubeHistAt).c_str(), fog_before, fog_after, fog_before > 0.0 ? fog_after / fog_before : 0.0, c.w[kCntFogAfterN],
                  c.w[kCntFogBeforeN], c.w[kCntWritten], c.w[kCntPaths], c.w[kCntSkyHit], s.accumulated, s.cap, s.held, s.resets[1], s.resets[2], s.resets[3], s.resets[4], s.resets[5], s.resets[6]);
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: lights %s (%d candidates, %u game lamps%s, %u in the grid%s): %u pixels with a light kept, %u with candidates none of which reached them, %u shadow rays, %u pixels on an emitter's own surface (the game's colour stays), "
                      "\nvk: rt path: the lantern lights' pass stood aside %u frames; bounce %s%s: %u rays met a surface (%u sun rays, %u light rays; colour from a residual %u, a texture %u, the mean albedo %u)",
                      s.lights ? "on" : "off", s.cands, s.game_lamps, s.list ? "" : " (no list)", s.grid_lights, s.grid ? "" : " (no grid)", c.w[kCntLightPicks], c.w[kCntLightNone], c.w[kCntLightRays], c.w[kCntEmissive],
                      s.di_aside, s.bounce ? "on" : "off", s.bounce ? (s.hit_pipe ? ", hits by the game's textures" : (std::string(", hits by the mean albedo (") + s.hit_why + ")").c_str()) : "", c.w[kCntBounceHit],
                      c.w[kCntBounceSun], c.w[kCntBounceLight], c.w[kCntHitRecord], c.w[kCntHitTexture], c.w[kCntHitMean]);
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: per-pixel reset %s: %u pixels restarted by a changed distance, normal or albedo, %u cut short beside one that restarted, %u cut short by a change of the game's own colour",
                      s.movers ? "on" : "off", c.w[kCntMoved], c.w[kCntNear], c.w[kCntLumaShort]);
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: paths of up to %d bounces: %u rays met a surface past the first, the roulette ended %u paths and let %u go on (%.1f %%), specular ray %s: %u rays, %u met a surface; about %.2f rays a covered pixel; hit distances: diffuse %.2f m on average over %u hits, specular %.2f m over %u",
                      s.depth, c.w[kCntBounceMore], c.w[kCntRouletteKilled], c.w[kCntRouletteKept],
                      c.w[kCntRouletteKilled] + c.w[kCntRouletteKept] ? 100.0 * c.w[kCntRouletteKept] / (c.w[kCntRouletteKilled] + c.w[kCntRouletteKept]) : 0.0, s.spec ? "on" : "off", c.w[kCntSpecRays], c.w[kCntSpecMet],
                      c.w[kCntWritten] ? static_cast<double>(c.w[kCntPaths] + c.w[kCntBounceSun] + c.w[kCntBounceLight]) / c.w[kCntWritten] : 0.0,
                      c.w[kCntSkyHit] ? 0.01 * c.w[kCntDiffDist] / c.w[kCntSkyHit] : 0.0, c.w[kCntSkyHit], c.w[kCntSpecMet] ? 0.01 * c.w[kCntSpecDist] / c.w[kCntSpecMet] : 0.0, c.w[kCntSpecMet]);
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: motion (camera %s): %u covered pixels have their place on the screen in the frame before, %u of them (%.1f %%) the same surface there, %u moved by over half a texel (%.2f texels on average)",
                      s.camera_moved ? "moved" : "still", c.w[kCntMotionOn], c.w[kCntMotionOk], c.w[kCntMotionOn] ? 100.0 * c.w[kCntMotionOk] / c.w[kCntMotionOn] : 0.0, c.w[kCntMotionMoved],
                      c.w[kCntMotionMoved] ? c.w[kCntMotionShift] / (16.0 * c.w[kCntMotionMoved]) : 0.0);
    at = static_cast<int>(std::strlen(buf));
    if (s.denoise && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        const double cov = c.w[kCntPdCovered] ? c.w[kCntPdCovered] : 1.0;
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: denoiser on (%d filter steps): %u covered pixels, diffuse history carried for %.1f %% (mean length %.1f frames), specular found at the virtual place for %.1f %% and at the surface's own for %.1f %%, none for %.1f %% (mean length %.1f), "
                      "%u samples cut as fireflies",
                      s.dn_passes, c.w[kCntPdCovered], 100.0 * c.w[kCntPdReused] / cov, c.w[kCntPdDiffLength] / cov, 100.0 * c.w[kCntPdSpecVirtual] / cov, 100.0 * c.w[kCntPdSpecSurface] / cov, 100.0 * c.w[kCntPdSpecNone] / cov,
                      c.w[kCntPdSpecLength] / cov, c.w[kCntPdClamped]);
    }
    return buf;
}

inline constexpr size_t kLineMost = 900;
/// The status line's lines, for the log: one logf each
inline std::vector<std::string> status_lines(const Snapshot& s, const Counts& c) {
    const std::string all = status_line(s, c);
    std::vector<std::string> lines;
    size_t from = 0;
    while (from <= all.size()) {
        size_t to = all.find('\n', from);
        if (to == std::string::npos) to = all.size();
        if (to > from) lines.push_back(all.substr(from, to - from));
        from = to + 1;
    }
    return lines;
}

}  // namespace mkwvk::rt_pt
