// The lantern lights in the picture (RX_VK_RT bit 32, vk_rt_di.cpp, shaders/rt_di.comp and rt_di_up.comp, docs/ray-tracing.md, Lantern lights in the picture): the pure
// rules, with no Vulkan in them so that tests/test_rt_di.py can build and run them without the game. Which bits go together, the calibration of the term's strength, the
// size the pass runs at, the control file's words and the status line's text. The shaders have the same arithmetic written the same way.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "rt_show_policy.h"

namespace mkwvk::rt_di {

constexpr int kBit = 32, kGiBit = 4;   // (RX_VK_RT: the lantern lights in the picture; and global illumination, whose term they are added to)

/// The bits in use: bit 32 needs bit 4. The lantern lights reach the lit programs through global illumination's added term (rt_gi_spirv.h: `ambient * scale + added`), which only
/// exists with the GI bit (the programs are patched, their set made and the passes run for it); with the GI bit off a zero term would need #727's patch and set to run for
/// something that makes no light, which is more than a small change. So bit 32 alone is not on (di::present says so once)
inline int gate(int mode) { return (mode & kBit) != 0 && (mode & kGiBit) == 0 ? mode & ~kBit : mode; }
/// Bit 32 was asked for and is refused for want of bit 4
inline bool refused(int mode) { return (mode & kBit) != 0 && (mode & kGiBit) == 0; }

/// The game's lamp list (RX_VK_RT_LIGHTS) is read when its switch says so or bit 32 is on: the lights we make are in `rt::lights()` and the grid only with it
inline bool lamp_list_wanted(bool switch_on, int mode) { return switch_on || (mode & kBit) != 0; }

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

/// The size the pass is computed at, as a divisor of the scene's size: 2 (half, the default) or 1 (full). RX_VK_RT_DI_SIZE=<half|full|2|1>; the control file's `disize=`
enum : int { kHalf = 2, kFull = 1 };
inline int size_div_from(const char* text) {
    if (!text || !*text) return kHalf;
    if (!std::strcmp(text, "full") || !std::strcmp(text, "1")) return kFull;
    return kHalf;   // ("half", "2", unset, or anything else)
}
inline const char* size_name(int div) { return div == kFull ? "full" : "half"; }
/// The pass's size for a scene's: rounded up, as global illumination's half-size passes are
inline uint32_t size_of(uint32_t scene, int div) { return div <= 1 ? scene : (scene + static_cast<uint32_t>(div) - 1) / static_cast<uint32_t>(div); }

/// What the control file says while the game runs (RX_VK_RT_LAMPS_CTL, the lamp shadows' file: its words are read there too and the others ignored here)
struct Live {
    bool enabled = true;    // (`di=0|1`: the term is added or not; the passes do not run when it is not)
    int div = kHalf;        // (`disize=half|full`)
};
/// One word of the file: true when it is one of ours (`di=0|1`, `disize=half|full|1|2`) and applied. Anything else is the lamp shadows'
inline bool apply_word(const char* word, Live& live) {
    if (!std::strncmp(word, "di=", 3)) return live.enabled = std::atoi(word + 3) != 0, true;
    if (!std::strncmp(word, "disize=", 7)) return live.div = size_div_from(word + 7), true;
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
    return live.enabled != before.enabled || live.div != before.div;
}

/// Why a frame has no term from the pass, or null when it has one (the status line's words)
enum class Why : uint8_t { kNone, kOff, kNoGi, kNoLights, kNoDevice, kNoPipe, kNoTlas, kNoList, kNoImages, kNoViews, kNoBits };
inline const char* why_text(Why w) {
    switch (w) {
    case Why::kNone: return nullptr;
    case Why::kOff: return "switched off (di=0)";
    case Why::kNoGi: return "global illumination made no frame (the game's own picture is shown, or there is no scene)";
    case Why::kNoLights: return "no lights in the grid";
    case Why::kNoDevice: return "the device does not trace";
    case Why::kNoPipe: return "a pipeline was not made";
    case Why::kNoTlas: return "no top level this frame";
    case Why::kNoList: return "the game's lamp list is not read yet";
    case Why::kNoImages: return "its images were not made";
    case Why::kNoViews: return "no view of the scene's depth";
    case Why::kNoBits: return "the cut-outs' bits are not baked yet";
    }
    return "?";
}

/// The status line (every 600 frames): `vk: rt di: on|off, <half|full> size (<w>x<h>), <n> lights in the grid; the term was added this frame | was not added this frame (<why>);
/// <a> of <f> frames since the last line had it`
inline std::string status_line(bool enabled, int div, uint32_t width, uint32_t height, uint32_t lights, Why last, uint32_t added_frames, uint32_t frames) {
    char buf[512];
    int at = std::snprintf(buf, sizeof buf, "vk: rt di: %s, %s size (%ux%u), %u lights in the grid; ", enabled ? "on" : "off", size_name(div), size_of(width, div), size_of(height, div), lights);
    if (const char* why = why_text(last)) at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "the term was not added this frame (%s)", why);
    else at += std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "the term was added this frame");
    std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "; %u of %u frames since the last line had it (RX_VK_PASS_TIMING=1 times the pass: rt di)", added_frames, frames);
    return buf;
}

}  // namespace mkwvk::rt_di
