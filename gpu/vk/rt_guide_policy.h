// The guide buffers' pure rules (vk_rt_guides.cpp, rt_guide_spirv.h, shaders/rt_guide_view.comp, docs/ray-tracing.md, Guide buffers): what the images hold and how a pixel's
// "no guide" is told, the switch, the descriptor set a patched program takes, the debug views' colours, the status line. Nothing of Vulkan here, so that tests/test_rt_guides.py
// can build and run them without the game. The shaders have the same arithmetic written the same way.
//
// THE IMAGES (the scene's size, written by the game's lit fragment programs after a SPIR-V patch, rt_guide_spirv.h; the formats are what the consumers of the design study
// (work/rt/research/design-guide-buffers.md, section 1) take as they are):
//   normal     RGBA16F   rgb: the shading normal, world space, unit length, the normal map in it (the diffuse environment lookup's direction, turned back to the world: x, y, -z);
//                        a: the roughness, linear (the specular lookup's level is that times the cube's blurriest level; the game's GGX takes its square). DLSS Ray
//                        Reconstruction takes a world-space normal in RGB16F with the roughness in the alpha as it is; NRD's packing is a pass from it.
//   albedo     RGBA8     rgb: the diffuse albedo, the factor the lighting loop's accumulators multiply the light with (clamped to 0..1 by the format); a: 1. No sRGB view.
//   specular   RGBA8     rgb: F0, the specular reflectance at normal incidence (the constant 0.04 of the world, character and mesh programs; the programs that take it from
//                        a material are written as 0.04 and marked); a: the FLAGS below, a byte over 255. A pixel no patched program wrote has all four channels 0:
//                        flags 0 is "no guide". (The image is cleared to that at the first patched draw of each frame, so nothing is last frame's.)
// Specular albedo (F0 times the environment BRDF's scale and bias, what Ray Reconstruction wants) is not stored: it is a function of F0, the roughness and N.V, all of which
// a consumer has; `specular_albedo` below is that function.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace mkwvk::rt_guide {

/// (ours: the late layers) A blended draw of a lit program is a SURFACE layer (a decal, a terrain blend, moss over rock: it paints over the depth the face wrote, lit by the game's lighting like the face) when it
/// tests depth, does not write it and blends by the standard alpha (source alpha, one minus source alpha); an effect (an additive glow, smoke, water, a glass that writes depth) is not. NVN blend factors: 5 and 6.
/// The late rule scales the mode's colour by the layer's change as a ratio for such a pixel (the layer is an albedo: its game lighting is not carried over), else adds the difference
inline bool surface_layer(bool depth_test, bool depth_write, uint32_t src_rgb, uint32_t dst_rgb) { return depth_test && !depth_write && src_rgb == 5 && dst_rgb == 6; }
/// The class of a blended lit draw for the late rule: 0 none (an effect: an additive glow, no depth test), 1 a decal (alpha blend, depth tested, no depth write: paints over the face's depth), 2 a depth-writing alpha layer (a terrain blend,
/// vegetation cards, a translucent surface: alpha blend, depth tested and written). `latesurface=1` takes class 1 as a surface, `latesurface=2` both
inline uint32_t surface_class(bool depth_test, bool depth_write, uint32_t src_rgb, uint32_t dst_rgb) { return !depth_test || src_rgb != 5 || dst_rgb != 6 ? 0u : depth_write ? 2u : 1u; }

constexpr uint32_t kBindings = 4;   // (the set's storage images: the normal, the albedo, the specular, and (ours, the emission guide: rt_guide_emission.h) the emission, R11G11B10, 0 where no program stored one)

/// The flags byte (the specular image's alpha, flags / 255). 0: no guide
enum : uint32_t {
    kFlagShading = 1,   // (the normal and the roughness were written)
    kFlagAlbedo = 2,    // (the albedo was written: the program's accumulators were found; else its rgb is 0)
    kFlagF0Fixed = 4,   // (F0 is the program's constant 0.04)
    kFlagOrderGuess = 8,   // (the albedo's, or a material F0's, channels are in the program's own order, not proven to be red, green, blue by the sun's colour words)
    kFlagF0Read = 16,   // (F0 is a material's: lerp(0.04, the colour, the metal factor), read out of the program; neither this nor kFlagF0Fixed: a material's F0 the patch did not find,
                        //  0.04 written, so approximate)
    kFlagGround = 32,   // (ours: a harmonics' ground program stored it (rt_guide_sh.h): the mode's albedo pass may take its albedo again, terrainalb)
    kFlagKnown = 31,   // (the five bits above; kFlagGround is ours, beside them)
};
inline float flags_to_alpha(uint32_t flags) { return static_cast<float>(flags) / 255.0f; }
inline uint32_t flags_of_alpha(float alpha) { return static_cast<uint32_t>(std::lround(std::min(std::max(alpha, 0.0f), 1.0f) * 255.0f)) & 0xffu; }

/// The kinds of pixel, by what a consumer may use
enum class Kind : uint8_t { kNone, kShadingOnly, kFull };
inline Kind kind_of(uint32_t flags) {
    if (!(flags & kFlagShading)) return Kind::kNone;
    return (flags & kFlagAlbedo) ? Kind::kFull : Kind::kShadingOnly;
}
/// A pixel the lantern lights' deferred pass lights: normal, roughness and albedo
inline bool usable(uint32_t flags) { return kind_of(flags) == Kind::kFull; }

/// The environment BRDF's scale and bias (Karis, "Real Shading in Unreal Engine 4", the analytic fit of Lazarov / Karis as the DLSS Ray Reconstruction guide gives it:
/// EnvBRDFApprox2): the specular albedo is f0 * scale + bias
inline void env_brdf(float n_dot_v, float roughness, float* scale, float* bias) {
    const float x = std::min(std::max(roughness, 0.0f), 1.0f), v = std::min(std::max(n_dot_v, 0.0f), 1.0f);
    // (the fit as published: c0 = (-1, -0.0275, -0.572, 0.022), c1 = (1, 0.0425, 1.04, -0.04); r = roughness * c0 + c1; a004 = min(r.x^2, 2^(-9.28 v)) * r.x + r.y; AB = (-1.04, 1.04) * a004 + r.zw)
    const float rx = x * -1.0f + 1.0f, ry = x * -0.0275f + 0.0425f, rz = x * -0.572f + 1.04f, rw = x * 0.022f + -0.04f;
    const float a004 = std::min(rx * rx, std::exp2(-9.28f * v)) * rx + ry;
    *scale = -1.04f * a004 + rz;
    *bias = 1.04f * a004 + rw;
}
/// F0 times the scale plus the bias, for one channel
inline float specular_albedo(float f0, float n_dot_v, float roughness) {
    float scale = 0.0f, bias = 0.0f;
    env_brdf(n_dot_v, roughness, &scale, &bias);
    return std::min(std::max(f0 * scale + bias, 0.0f), 1.0f);
}

// ---- the switch ---------------------------------------------------------------------------------------------------------------------------------------------------------

/// RX_VK_RT_GUIDES=<0|1>: set, it decides; unset, the guides are on when a consumer needs them (`consumer`: the lantern lights' deferred way is wanted)
inline bool guides_from(const char* text, bool consumer) {
    if (!text || !*text) return consumer;
    return std::strcmp(text, "0") && std::strcmp(text, "off") && std::strcmp(text, "false") && std::strcmp(text, "no");
}

/// The lantern lights' way in: injected (into global illumination's added term, before the lit draws) or deferred (a pass on the guides after them)
enum class Way : uint8_t { kInject, kDeferred };
/// RX_VK_RT_DI_WAY=<inject|deferred> and the control file's `diway=`: what was asked. "auto" (unset, or anything else): the deferred way when the guides are on
enum class Ask : uint8_t { kAuto, kInject, kDeferred };
inline Ask ask_from(const char* text) {
    if (text && !std::strcmp(text, "inject")) return Ask::kInject;
    if (text && !std::strcmp(text, "deferred")) return Ask::kDeferred;
    return Ask::kAuto;
}
/// The deferred way is wanted (and so the guides are, unless RX_VK_RT_GUIDES says no): everything but an explicit `inject`
inline bool deferred_wanted(Ask ask) { return ask != Ask::kInject; }
/// The way a frame goes: deferred where it was not refused (inject asked for) and the guides are on; else injected. `deferred_asked` is true for an explicit `deferred`: with
/// no guides it still cannot be, and the line says why (way_note)
inline Way way_of(Ask ask, bool guides_on) { return deferred_wanted(ask) && guides_on ? Way::kDeferred : Way::kInject; }
inline const char* way_name(Way way) { return way == Way::kDeferred ? "deferred" : "inject"; }

/// RX_VK_RT_DI_SPECULAR=<x> and `dispec=`: the highlights' strength against the diffuse term's (1)
constexpr float kSpecularMax = 16.0f;
inline float specular_from(const char* text, float otherwise = 1.0f) {
    if (!text || !*text) return otherwise;
    const double v = std::atof(text);
    return v >= 0.0 && v <= static_cast<double>(kSpecularMax) ? static_cast<float>(v) : otherwise;
}

/// The descriptor set a guide program takes: after the game's own (0), global illumination's, the reflections' and the lamp shadows', as each is in the program
inline uint32_t set_index(bool after_gi, uint32_t refl_set, uint32_t lamp_set) { return 1u + (after_gi ? 1u : 0u) + (refl_set ? 1u : 0u) + (lamp_set ? 1u : 0u); }
inline bool sets_fit(uint32_t set, uint32_t max_bound) { return set < max_bound; }

// ---- the debug views ----------------------------------------------------------------------------------------------------------------------------------------------

/// The Guide coverage view's colours (rt_guide_view.comp has the same table): by what the pixel has. Sky (depth 1): dark grey
enum Cover : uint32_t { kCoverSky, kCoverNone, kCoverShadingOnly, kCoverFull, kCoverFullGuess, kCoverFullMaterial, kCoverFullApprox };
inline Cover cover_of(uint32_t flags, bool sky) {
    if (sky) return kCoverSky;
    switch (kind_of(flags)) {
    case Kind::kNone: return kCoverNone;
    case Kind::kShadingOnly: return kCoverShadingOnly;
    case Kind::kFull:
        if (!(flags & (kFlagF0Fixed | kFlagF0Read))) return kCoverFullApprox;
        return (flags & kFlagF0Read) ? kCoverFullMaterial : (flags & kFlagOrderGuess) ? kCoverFullGuess : kCoverFull;
    }
    return kCoverNone;
}
inline void cover_colour(Cover c, float out[3]) {
    static const float t[7][3] = {{0.08f, 0.08f, 0.08f},   // sky
                                  {1.0f, 0.0f, 1.0f},      // a surface with no guide: magenta
                                  {1.0f, 0.85f, 0.0f},     // normal and roughness only (no albedo found): yellow
                                  {0.0f, 0.75f, 0.0f},     // everything, F0 the constant, channels proven: green
                                  {0.0f, 0.75f, 0.75f},    // everything, the albedo's channel order a guess: cyan
                                  {0.1f, 0.3f, 1.0f},      // everything, F0 a material's, read out: blue
                                  {0.6f, 0.3f, 0.8f}};     // everything, F0 a material's the patch did not find (0.04 written): purple
    for (int i = 0; i < 3; i++) out[i] = t[c < 7 ? c : 1][i];
}
/// The F0 view's scale (F0 times it: 0.04 shows as 0.4)
constexpr float kF0ViewScale = 10.0f;
/// The guide views are written into the scene's LINEAR colour, which the game exposes, tone maps and encodes for the display after: each value is raised to this power first (the encode's
/// undone: a normal's 0.5 grey would come out about 0.73), RX_VK_RT_VIEW_GAMMA (1 writes it as it was). And the normal-map detail view's white, in degrees (RX_VK_RT_VIEW_DETAIL)
constexpr float kViewGamma = 2.2f, kDetailWhiteDegrees = 30.0f;
inline float view_gamma_from(const char* text) {
    const double v = text && *text ? std::atof(text) : 0.0;
    return v >= 1.0 && v <= 4.0 ? static_cast<float>(v) : kViewGamma;
}
inline float detail_white_from(const char* text) {
    const double v = text && *text ? std::atof(text) : 0.0;
    return v >= 1.0 && v <= 90.0 ? static_cast<float>(v) : kDetailWhiteDegrees;
}
/// The detail view's value for the angle between the shading normal and the depth's (radians): 0 flat to 1 at the white angle
inline float detail_value(float radians, float white_degrees) { return std::min(std::max(radians / (white_degrees * 0.017453292519943295f), 0.0f), 1.0f); }

// ---- the status line ----------------------------------------------------------------------------------------------------------------------------------------------------

/// Why a lit program's module got no guide, or only part of it (the patch's counts, rt_guide_spirv.h Reason, by number)
struct Counts {
    long long modules = 0, full = 0, shading = 0, none = 0;   // (fragment modules read: with every guide, with the normal and roughness only, with none)
    long long order_guess = 0, material_f0 = 0;               // (of the patched: the albedo's channel order not proven, F0 not the constant)
};
/// `vk: rt guides: on, <w>x<h>; programs: <modules> read, <full> with every guide, <shading> with normal and roughness only, <none> with none (<why>); this frame <a> lit draws with
/// a guide, <b> with the "no guide" set (blended or not into the scene), <c> lit draws of a program with none (gi, reflection or lamp patched)`
inline std::string status_line(bool on, uint32_t width, uint32_t height, const Counts& c, const std::string& why_none, uint32_t with, uint32_t set_none, uint32_t without) {
    char buf[900];
    std::snprintf(buf, sizeof buf,
                  "vk: rt guides: %s, %ux%u; programs: %lld modules read, %lld with every guide (%lld of them with the albedo's channel order a guess, %lld with a material's F0), %lld with the normal "
                  "and roughness only, %lld with none (%s); a frame: %u lit draws with the guides, %u with the no-guide set (blended, or into another target), %u lit draws of a program with none",
                  on ? "on" : "off", width, height, c.modules, c.full, c.order_guess, c.material_f0, c.shading, c.none, why_none.empty() ? "-" : why_none.c_str(), with, set_none, without);
    return buf;
}

}  // namespace mkwvk::rt_guide
