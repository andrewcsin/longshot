// The lantern lights in the picture (RX_VK_RT bit 32, vk_rt_di.cpp, shaders/rt_di.comp and rt_di_up.comp, docs/ray-tracing.md, Lantern lights in the picture): the pure
// rules, with no Vulkan in them so that tests/test_rt_di.py can build and run them without the game. Which bits go together, the calibration of the term's strength, the
// size the pass runs at, the control file's words and the status line's text. The shaders have the same arithmetic written the same way.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "rt_guide_policy.h"
#include "rt_show_policy.h"

namespace mkwvk::rt_di {

constexpr int kBit = 32, kGiBit = 4;   // (RX_VK_RT: the lantern lights in the picture; and global illumination, whose term they are added to)

/// The bits in use: bit 32 needs bit 4 where the lights go in the INJECTED way. Injected, they reach the lit programs through global illumination's added term (rt_gi_spirv.h:
/// `ambient * scale + added`), which only exists with the GI bit (the programs are patched, their set made and the passes run for it); with the GI bit off a zero term would need #727's
/// patch and set to run for something that makes no light, which is more than a small change. The DEFERRED way (vk_rt_di_def.cpp) is a pass on the guide buffers after the lit draws
/// and needs no GI: bit 32 stands alone where that way is possible, i.e. the guides are not switched off (RX_VK_RT_GUIDES=0) and the way is not asked to be `inject`
/// (RX_VK_RT_DI_WAY). So bit 32 alone is not on only when it could only be injected (di::present says so once)
inline bool deferred_possible(const char* way, const char* guides) {
    return rt_guide::deferred_wanted(rt_guide::ask_from(way)) && rt_guide::guides_from(guides, true);
}
inline int gate(int mode, const char* way, const char* guides) { return (mode & kBit) != 0 && (mode & kGiBit) == 0 && !deferred_possible(way, guides) ? mode & ~kBit : mode; }
inline int gate(int mode) { return gate(mode, std::getenv("RX_VK_RT_DI_WAY"), std::getenv("RX_VK_RT_GUIDES")); }
/// Bit 32 was asked for and is refused: it could only be injected, and bit 4 is off
inline bool refused(int mode, const char* way, const char* guides) { return (mode & kBit) != 0 && (mode & kGiBit) == 0 && !deferred_possible(way, guides); }
inline bool refused(int mode) { return refused(mode, std::getenv("RX_VK_RT_DI_WAY"), std::getenv("RX_VK_RT_GUIDES")); }

/// The path-traced mode (bit 64) has the picture of the other parts itself but the reflections': its sun ray is the sun shadows' and the ambient occlusion's, its bounces the global illumination's, its
/// reservoir the lamps' and the lantern lights'; its specular ray is the reflections' on the surfaces it lights, but not on water (a blended surface it does not light). With it on, the bits it does not need are not run (the passes, the patched lit programs, their rays), unless RX_VK_RT_PT_ALSO is on, which keeps them beside it for
/// a comparison. What the mode itself reads is made under its own bit or none: the lamp list and the grid (lamp_list_wanted), the guides and the hit records (bit 64), the scene's top level, the instance store, the
/// cut-outs' bits and the bindless table (the scene's own switches)
inline bool path_also(const char* also) { return also && *also && std::atoi(also) != 0; }
/// (bit 8, the reflections, stays when it was asked for: the water is a blended lit surface the mode does not light, so it keeps the game's picture with the traced reflections, until the mode traces water itself)
inline int path_run_bits(int asked, const char* also) { return (asked & 64) != 0 && !path_also(also) ? 64 | (asked & 8) : asked; }
/// The bits asked for before the path-traced mode took the others' places (vk_rt_scene.cpp mode() records it, for the status line's first words)
inline int& path_asked_bits() {
    static int bits = 0;
    return bits;
}
/// Whether the other parts' rows stand aside now: the row (or RX_VK_RT, which wins over the rows) has the mode on and RX_VK_RT_PT_ALSO does not keep them. For the rows' own hint
inline bool path_aside_now(int row, const char* env_bits, const char* also) { return !path_also(also) && (env_bits ? (std::atoi(env_bits) & 64) != 0 : row != 0); }

/// The game's lamp list (RX_VK_RT_LIGHTS) is read when its switch says so or bit 32 is on: the lights we make are in `rt::lights()` and the grid only with it
inline bool lamp_list_wanted(bool switch_on, int mode) { return switch_on || (mode & kBit) != 0 || (mode & 64) != 0; }   // (bit 64: the path-traced mode lights its pixels by the lamps and the grid)

/// The term's strength. rt_light_radiance (shaders/rt_lights.glsl) is colour * attenuation * max(N . L, 0) / pi, the game's own lamp term before the albedo (lit-shader-lamps.md:
/// `colour * att * N.L * albedo / pi`). The added term of global illumination is in the same units: "the game's whole diffuse ambient, as irradiance over pi, before the albedo"
/// (rt_gi_spirv.h), what the lit programs multiply with the albedo and nothing else (no exposure, no 1/pi, rt_gi_upsample.comp stores the rays' mean radiance as it is). So the
/// game's own physics would add the sum of rt_light_radiance as it is (a factor of 1). The Lamps view shows kLampScale (pi) times the sum, written into the scene's colour over a
/// white surface: its pixel of 1.0 is a lamp's colour at full attenuation straight on. The term is calibrated to that, so that a white, fully diffuse surface has in the final picture
/// (an albedo of 1 times the added term, in the scene's linear colour as the view is written) what the view shows for the same lights and gain: the sum times pi. The live gain is
/// in the lights' colours (apply_gain, rt_emitters_policy.h) in both. A surface of albedo a gets a times that; the game's own lamps would give 1 / pi of it
constexpr float kUnitsOfAdded = 1.0f;   // (the added term's unit against rt_light_radiance's: the same, see above)
constexpr float kInjectScale = rt_show::kLampScale * kUnitsOfAdded;
/// The term for a pixel from the sum of its lights' rt_light_radiance times their visibility
inline float injected(float radiance_sum) { return radiance_sum * kInjectScale; }
/// What the Lamps view shows for the same sum, at its gain (RX_VK_RT_DEBUG_GAIN)
inline float lamps_view(float radiance_sum, float debug_gain = 1.0f) { return rt_show::lamp_term(radiance_sum, 1.0f) * debug_gain; }
/// What a surface of albedo `albedo` has of the term in the picture before the game's exposure: the lit programs multiply the added term with the albedo
inline float lit(float albedo, float radiance_sum) { return albedo * injected(radiance_sum); }

/// The size the pass is computed at, as a divisor of the scene's size: 2 (half) or 1 (full). RX_VK_RT_DI_SIZE=<half|full|2|1>; the control file's `disize=`. Unset: the deferred way
/// is at full size (a normal map's detail and a highlight are per pixel), the injected way at half (what it was)
enum : int { kHalf = 2, kFull = 1 };
inline int size_div_from(const char* text) {
    if (!text || !*text) return kHalf;
    if (!std::strcmp(text, "full") || !std::strcmp(text, "1")) return kFull;
    return kHalf;   // ("half", "2", unset, or anything else)
}
/// The size asked for: 0 none (the way's own), else kHalf or kFull
inline int size_ask_from(const char* text) {
    if (!text || !*text) return 0;
    if (!std::strcmp(text, "full") || !std::strcmp(text, "1")) return kFull;
    if (!std::strcmp(text, "half") || !std::strcmp(text, "2")) return kHalf;
    return 0;
}
using rt_guide::Way;
inline int size_div(int ask, Way way, int deferred = kFull) { return ask ? ask : way == Way::kDeferred ? deferred : kHalf; }
inline const char* size_name(int div) { return div == kFull ? "full" : "half"; }
/// The pass's size for a scene's: rounded up, as global illumination's half-size passes are
inline uint32_t size_of(uint32_t scene, int div) { return div <= 1 ? scene : (scene + static_cast<uint32_t>(div) - 1) / static_cast<uint32_t>(div); }

/// The fallback for a pixel with no guide (or none of its albedo): the deferred pass lights it from the normal the depth gives (the injected way's), the albedo the hue of the pixel's own lit
/// colour (its luminance taken out) at a fixed MID reflectance (0.5: what a surface that took the light and gave half of it back looks like: neither black nor white), diffuse only, no highlight.
/// Without it such a pixel (a character of a program with no cube lookup, a translucent) stays dark beside a lit wall. RX_VK_RT_DI_FALLBACK=<0|1> (1), RX_VK_RT_DI_MID=<x> (0.5)
constexpr float kMidReflectance = 0.5f;
inline int fallback_from(const char* text, int otherwise = 1) { return text && *text ? (std::atoi(text) != 0 ? 1 : 0) : otherwise; }
inline float mid_from(const char* text, float otherwise = kMidReflectance) {
    if (!text || !*text) return otherwise;
    const double v = std::atof(text);
    return v > 0.0 && v <= 1.0 ? static_cast<float>(v) : otherwise;
}
/// The lights a pixel traces (the deferred way): a RELATIVE CUT and a FLOOR. For a pixel every light of its cell gets a weight w_j, the luminance of what it would add unshadowed (albedo * diffuse_j +
/// highlights * spec_j); only the lights with w_j >= cut * sum(w) trace a shadow ray, and always the heaviest one; the lights left out are added times the weighted mean visibility of the traced
/// ones (sum(w_j vis_j) / sum(w_j) over the traced), so a pixel shadowed from its main lights takes no light leaked from the small ones. cut 0: every light traced, nothing scaled (today's picture).
/// The FLOOR (both sizes: the half-size pass reads the scene's colour at its texel's pixel too): when scale * sum(w) is under `floor` times the luminance of the pixel's own colour the pixel takes nothing and traces nothing; 0: never.
/// `dicut=<0..0.25>`, `difloor=<0..0.1>` in the control file, RX_VK_RT_DI_CUT, RX_VK_RT_DI_FLOOR at the start
constexpr float kCutDefault = 0.02f, kCutMost = 0.25f, kFloorDefault = 0.005f, kFloorMost = 0.1f;
inline float cut_from(const char* text, float otherwise = kCutDefault) { return text && *text ? std::min(std::max(static_cast<float>(std::atof(text)), 0.0f), kCutMost) : otherwise; }
inline float floor_from(const char* text, float otherwise = kFloorDefault) { return text && *text ? std::min(std::max(static_cast<float>(std::atof(text)), 0.0f), kFloorMost) : otherwise; }
/// The two values travel in the pass's `div` word, in the bits the divisor, the fallback and the mid leave: the cut in bits 24..31, the floor in bits 10..15, each a code whose square is the value
/// (finer where the values are small): cut = (code / 255)^2 * 0.25, floor = (code / 63)^2 * 0.1. A value of 0 is the code 0 and decodes to exactly 0
inline int cut_code(float cut) { return static_cast<int>(std::lround(std::sqrt(std::min(std::max(cut, 0.0f), kCutMost) / kCutMost) * 255.0f)); }
inline int floor_code(float fl) { return static_cast<int>(std::lround(std::sqrt(std::min(std::max(fl, 0.0f), kFloorMost) / kFloorMost) * 63.0f)); }
inline float cut_of_code(int code) { const float x = static_cast<float>(code & 255) / 255.0f; return x * x * kCutMost; }
inline float floor_of_code(int code) { const float x = static_cast<float>(code & 63) / 63.0f; return x * x * kFloorMost; }
/// Whether a light of weight w traces: the cut is off, or it is the heaviest, or it weighs at least cut times the sum
inline bool traces(float w, float wsum, float cut, bool heaviest) { return cut <= 0.0f || heaviest || w >= cut * wsum; }
/// Whether the floor takes the pixel: the unshadowed sum (scale times the weights' sum) is under floor times its own colour's luminance
inline bool floored(float scale, float wsum, float own_luma, float fl) { return fl > 0.0f && scale * wsum < fl * own_luma; }
/// One pixel's sum of a term over its lights with the cut: w the weights, term the unshadowed terms, vis the visibilities (read only for a light that traces). Lights with a negative
/// weight do not reach the pixel and are not counted. *rays gets the lights traced
inline float cut_sum(const float* w, const float* term, const float* vis, int n, float cut, int* rays) {
    float wsum = 0.0f, wmax = -1.0f;
    int heavy = 0;
    for (int j = 0; j < n; j++)
        if (w[j] >= 0.0f) {
            wsum += w[j];
            if (w[j] > wmax) wmax = w[j], heavy = j;
        }
    float traced_sum = 0.0f, left = 0.0f, wvis = 0.0f, wtraced = 0.0f;
    int count = 0;
    for (int j = 0; j < n; j++) {
        if (w[j] < 0.0f) continue;
        if (traces(w[j], wsum, cut, j == heavy)) traced_sum += term[j] * vis[j], wvis += w[j] * vis[j], wtraced += w[j], count++;
        else left += term[j];
    }
    if (rays) *rays = count;
    return traced_sum + left * (wtraced > 0.0f ? wvis / wtraced : 1.0f);
}
/// The row's quality steps (the Ray-traced lantern lights row, opts.rt_di, as the AO row's: Off, Low, Medium, High, Ultra; Off or On is read once at the start, the step every frame; the deferred way's):
/// Low half size, cut 0.10; Medium half size, cut 0.05; High full size, cut 0.05; Ultra full size, every light traced (cut 0, floor 0). The floor is 0.005 for the first three. With `RX_VK_RT` given
/// and the row Off the step is High (as the AO takes Ultra there). The control file's and the environment's `disize=`, `dicut=`, `difloor=` go over the step while they are set
enum : int { kStepOff = 0, kStepLow = 1, kStepMedium = 2, kStepHigh = 3, kStepUltra = 4 };
struct Quality {
    int div;
    float cut, floor;
};
inline int step_of(int row) { return row >= kStepLow ? (row > kStepUltra ? kStepUltra : row) : kStepHigh; }
inline Quality quality_of(int step) {
    switch (step) {
    case kStepLow: return {kHalf, 0.10f, kFloorDefault};
    case kStepMedium: return {kHalf, 0.05f, kFloorDefault};
    case kStepUltra: return {kFull, 0.0f, 0.0f};
    default: return {kFull, 0.05f, kFloorDefault};
    }
}
inline const char* step_name(int step) {
    static const char* const t[] = {"Off", "Low", "Medium", "High", "Ultra"};
    return step >= 0 && step <= kStepUltra ? t[step] : t[kStepHigh];
}
/// What the Insert menu compares for a restart on the Ray-traced lantern lights row: only Off against not Off needs one, the steps are live. A start with `RX_VK_RT` given that has bit 32
/// (the bits come from the environment, whatever the row says) counts as on at all times, so the row leaving Off is no restart either
inline bool env_bit(const char* text) { return text && *text && (std::atoi(text) & kBit) != 0; }
inline int restart_value(int row, const char* env) { return row != 0 || env_bit(env) ? 1 : 0; }
/// The shader's packing into the pass's `div` word (the push constants are full at 128 bytes): bits 0..7 the divisor, 8..9 the fallback, 10..15 the floor's code, 16..23 the mid reflectance times 255, 24..31 the cut's code
inline int pack_div(int div, int fallback, float mid, float cut = 0.0f, float fl = 0.0f) {
    return static_cast<int>((static_cast<uint32_t>(div & 255)) | (static_cast<uint32_t>(fallback & 3) << 8) | (static_cast<uint32_t>(floor_code(fl)) << 10) |
                            (static_cast<uint32_t>(std::lround(std::min(std::max(mid, 0.0f), 1.0f) * 255.0f)) << 16) | (static_cast<uint32_t>(cut_code(cut)) << 24));
}

/// What the control file says while the game runs (RX_VK_RT_LAMPS_CTL, the lamp shadows' file: its words are read there too and the others ignored here)
struct Live {
    bool enabled = true;                          // (`di=0|1`: the term is added or not; the passes do not run when it is not)
    int size = 0;                                 // (`disize=half|full`: 0 until asked, then the way's own is not used)
    rt_guide::Ask ask = rt_guide::Ask::kAuto;     // (`diway=auto|inject|deferred`; RX_VK_RT_DI_WAY at the start)
    float spec = 1.0f;                            // (`dispec=<x>`: the highlights' strength against the diffuse term's; RX_VK_RT_DI_SPECULAR at the start)
    int fallback = 1;                             // (`difallback=0|1`: a pixel with no guide, or none of its albedo, is lit from the depth's normal and its own lit colour's hue; RX_VK_RT_DI_FALLBACK)
    bool spec_named = false;                      // (`dispec=` was set: it wins over the Highlights look row, rt_look.h, which is where the strength lives)
    float mid = kMidReflectance;                  // (`dimid=<x>`: that hue's reflectance, 0 to 1; RX_VK_RT_DI_MID)
    float cut = -1.0f;                            // (`dicut=<0..0.25>`: the relative cut, the deferred way; RX_VK_RT_DI_CUT; -1 until asked: the row's step)
    float floor = -1.0f;                          // (`difloor=<0..0.1>`: the floor; RX_VK_RT_DI_FLOOR; -1 until asked: the row's step)
};
/// The highlights' strength the pass uses: the control file's `dispec=` while it is set (a test's tool), else the Highlights look row's `row` (rt::look::highlights())
inline float spec_now(const Live& live, float row) { return live.spec_named ? live.spec : row; }
/// One word of the file: true when it is one of ours (`di=0|1`, `disize=half|full|1|2`, `diway=inject|deferred|auto`, `dispec=<x>`) and applied. Anything else is the lamp shadows'
inline bool apply_word(const char* word, Live& live) {
    if (!std::strncmp(word, "di=", 3)) return live.enabled = std::atoi(word + 3) != 0, true;
    if (!std::strncmp(word, "disize=", 7)) return live.size = size_ask_from(word + 7), true;
    if (!std::strncmp(word, "diway=", 6)) return live.ask = rt_guide::ask_from(word + 6), true;
    if (!std::strncmp(word, "dispec=", 7)) return live.spec = rt_guide::specular_from(word + 7, live.spec), live.spec_named = true, true;
    if (!std::strncmp(word, "difallback=", 11)) return live.fallback = fallback_from(word + 11, live.fallback), true;
    if (!std::strncmp(word, "dimid=", 6)) return live.mid = mid_from(word + 6, live.mid), true;
    if (!std::strncmp(word, "dicut=", 6)) return live.cut = cut_from(word + 6, live.cut), true;
    if (!std::strncmp(word, "difloor=", 8)) return live.floor = floor_from(word + 8, live.floor), true;
    return false;
}
/// The file's whole text (words split by blanks, as the lamp shadows' reader splits them): whether anything of ours changed
inline bool apply_text(const std::string& text, Live& live) {
    const Live before = live;
    static const char* const gaps = " \r\n\t";
    for (size_t at = text.find_first_not_of(gaps); at != std::string::npos;) {
        const size_t end = text.find_first_of(gaps, at);
        apply_word(text.substr(at, end == std::string::npos ? std::string::npos : end - at).c_str(), live);
        at = end == std::string::npos ? end : text.find_first_not_of(gaps, end);
    }
    return live.enabled != before.enabled || live.size != before.size || live.ask != before.ask || live.spec != before.spec || live.fallback != before.fallback || live.mid != before.mid || live.cut != before.cut || live.floor != before.floor;
}

/// What the pass runs with: the row's step (`row`: opts.rt_di) with the control file's and the environment's asks over it
inline Quality quality_now(const Live& live, int row) {
    Quality q = quality_of(step_of(row));
    if (live.size) q.div = live.size;
    if (live.cut >= 0.0f) q.cut = live.cut;
    if (live.floor >= 0.0f) q.floor = live.floor;
    return q;
}

/// The way a frame goes: the control file's `diway=` (RX_VK_RT_DI_WAY at the start) over the guides being on (rt_guide_policy.h way_of); the injected way also needs bit 4, which the caller says
inline Way way_of(const Live& live, bool guides_on) { return rt_guide::way_of(live.ask, guides_on); }

// ---- the deferred way's arithmetic (shaders/rt_di_def.comp has the same, written the same way) -----------------------------------------------------------------
// A pixel with a guide gets, from each light of its cell with the traced visibility vis, in the units of the lit programs' light before the albedo (rt_light_incident: colour times
// attenuation; the live gain is in the colour):
//     colour += kInjectScale * ( albedo * incident * (N.L / pi) * vis  +  spec_strength * incident * lobe * vis )
// the first the injected term (rt_light_radiance times kInjectScale, then times the albedo in the lit program), so a surface both ways serve gets the same with the same normal; the
// second the game's own specular term of a lamp (lit-shader-lamps.md Q2, read in the world program's text: `colour * att * F * D * Vis * N.L`, D of alpha = roughness^2 with its 1/pi, Vis
// of Schlick-GGX with k = (roughness + 1)^2 / 8 and the 1/4, F Schlick's with the game's exponent), at the same scale: the game's lamps would give both with 1 / pi of it, and the
// injected diffuse is pi times the game's, so the highlight keeps the game's ratio of the two by taking pi too.
constexpr float kInvPi = 0.31830988618f;
inline float fresnel(float f0, float v_dot_h) { return f0 + (1.0f - f0) * std::exp2(v_dot_h * (-5.55472994f * v_dot_h - 6.98316002f)); }
inline float ggx(float n_dot_h, float alpha) {
    const float d = std::fma(std::fma(alpha * alpha, n_dot_h, -n_dot_h), n_dot_h, 1.0f), r = alpha / std::max(d, 1e-6f);
    return r * r * kInvPi;
}
/// Vis = G / (4 N.L N.V), G the Schlick-GGX of the game (k = (roughness + 1)^2 / 8), the way the program has it: 1 / (k + N.L (1 - k)) / 4 / (k + N.V (1 - k)), at least 0
inline float visibility(float n_dot_l, float n_dot_v, float roughness) {
    const float k = (0.5f * roughness + 0.5f) * (0.5f * roughness + 0.5f) * 0.5f;
    return std::max(0.0f, (1.0f / std::fma(1.0f - k, n_dot_l, k)) * 0.25f * (1.0f / std::fma(1.0f - k, n_dot_v, k)));
}
/// A sphere light's angular size widens the lobe (Karis, Real Shading in UE4, 2013: alpha' = saturate(alpha + radius / (3 distance)), the lobe's energy kept by (alpha / alpha')^2); a point
/// (radius 0) is alpha as it was. radius_over_distance: the light's radius over its distance from the pixel
inline float widened(float alpha, float radius_over_distance) { return std::min(1.0f, alpha + radius_over_distance / 3.0f); }
/// The specular lobe of one light: F * D * Vis * N.L (the light's colour, attenuation and visibility not in it), with the lobe widened by the light's size
inline float lobe(float n_dot_l, float n_dot_v, float n_dot_h, float v_dot_h, float roughness, float f0, float radius_over_distance) {
    const float alpha = roughness * roughness, wide = widened(alpha, radius_over_distance), normalise = wide > 0.0f ? (alpha / wide) * (alpha / wide) : 1.0f;
    return fresnel(f0, v_dot_h) * ggx(n_dot_h, wide) * normalise * visibility(n_dot_l, n_dot_v, roughness) * n_dot_l;
}
/// The diffuse term of the deferred way for a white-light sum of rt_light_radiance times visibility: what the injected way adds to the pixel's colour (before the game's exposure)
inline float deferred_diffuse(float albedo, float radiance_sum) { return albedo * injected(radiance_sum); }
/// The highlight's term for a sum of incident * lobe * visibility
inline float deferred_specular(float lobe_sum, float strength) { return strength * lobe_sum * kInjectScale; }

/// Why a frame has no term from the pass, or null when it has one (the status line's words)
enum class Why : uint8_t { kNone, kOff, kNoGi, kNoLights, kNoDevice, kNoPipe, kNoTlas, kNoList, kNoImages, kNoViews, kNoBits, kNoGuides, kNoFog, kPath };
inline const char* why_text(Why w) {
    switch (w) {
    case Why::kNone: return nullptr;
    case Why::kOff: return "switched off (di=0)";
    case Why::kPath: return "the path-traced mode lit the covered pixels with these lights this frame";
    case Why::kNoGi: return "global illumination made no frame (the game's own picture is shown, or there is no scene)";
    case Why::kNoLights: return "no lights in the grid";
    case Why::kNoDevice: return "the device does not trace";
    case Why::kNoPipe: return "a pipeline was not made";
    case Why::kNoTlas: return "no top level this frame";
    case Why::kNoList: return "the game's lamp list is not read yet";
    case Why::kNoImages: return "its images were not made";
    case Why::kNoViews: return "no view of the scene's depth";
    case Why::kNoBits: return "the cut-outs' bits are not baked yet";
    case Why::kNoGuides: return "no guide buffers this frame (no patched lit draw into the scene)";
    case Why::kNoFog: return "no fog composite into the scene this frame (the game's own picture is shown, or there is no scene)";
    }
    return "?";
}

/// What the deferred pass counted on the frame it last read back (a few frames old): the scene's pixels (sky left out) it lit with a guide, lit by the fallback (no guide or no albedo), and
/// left unlit (no guide and no fallback)
struct Pixels {
    bool known = false;
    uint64_t with = 0, without = 0, fallback = 0;
    uint64_t lights = 0, rays = 0, lit = 0, floored = 0;   // (the lights looked at and the shadow rays traced, of the `lit` pixels whose cell holds a light; the pixels the floor took)
};

/// The status line (every 600 frames): `vk: rt di: on|off, <inject|deferred> way, <half|full> size (<w>x<h>), <n> lights in the grid, highlights x<s>; the term was added this frame | was
/// not added this frame (<why>); <a> of <f> frames since the last line had it; <p> pixels with a guide, <q> without (the sky left out; counted by the pass, a few frames old)`
inline std::string status_line(bool enabled, Way way, int div, uint32_t width, uint32_t height, uint32_t lights, float spec, Why last, uint32_t added_frames, uint32_t frames, const Pixels& px, float cut = -1.0f, float fl = -1.0f) {
    char buf[1000];
    int at = std::snprintf(buf, sizeof buf, "vk: rt di: %s, %s way, %s size (%ux%u), %u lights in the grid, highlights x%.2f; ", enabled ? "on" : "off", rt_guide::way_name(way), size_name(div),
                           size_of(width, div), size_of(height, div), lights, static_cast<double>(spec));
    if (const char* why = why_text(last)) at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "the term was not added this frame (%s)", why);
    else at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "the term was added this frame");
    at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "; %u of %u frames since the last line had it", added_frames, frames);
    if (px.known)
        at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "; %llu pixels with every guide, %llu lit by the fallback (no guide, or no albedo: the depth's normal, the hue of their own light), %llu with none and not lit (the sky left out)",
                            static_cast<unsigned long long>(px.with), static_cast<unsigned long long>(px.fallback), static_cast<unsigned long long>(px.without));
    if (cut >= 0.0f && fl >= 0.0f) at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "; cut %.2f, floor %.3f", static_cast<double>(cut), static_cast<double>(fl));
    if (px.known && px.lit)
        at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "; %.1f lights a lit pixel, %.1f rays traced a lit pixel (%llu lit pixels, %llu taken by the floor)", static_cast<double>(px.lights) / static_cast<double>(px.lit),
                            static_cast<double>(px.rays) / static_cast<double>(px.lit), static_cast<unsigned long long>(px.lit), static_cast<unsigned long long>(px.floored));
    std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), " (RX_VK_PASS_TIMING=1 times the pass: rt di)");
    return buf;
}

}  // namespace mkwvk::rt_di
