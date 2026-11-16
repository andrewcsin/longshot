// The ray tracing's look settings (docs/ray-tracing.md, Look settings): what a player tunes by eye while playing, defined once. The menu's rows (vk_menu.cpp, the Look settings
// of the Graphics tab), the keys (F4 selects, F5 and F6 step the selected one), the on-screen line and the log, the options file's keys, the environment switches and the docs all
// come from kSettings. A setting's value is a STEP (an int in opts.rt_look, vk_menu.h); value() is what the step means, text() how it reads.
//
// A setting at its default changes nothing of what the parts do (the parts ask mask_values(), gi_strength() and the emitter values, which are the identity there), and #727's own
// switches and files win over a row where they name the same thing. Nothing of Vulkan here, so that tests/test_rt_look.py can build and run these rules without the game.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mkwvk::rt::look {

enum Id : int { kLantern, kWindow, kReach, kWarmth, kSunSoft, kSunSmooth, kAo, kBounce, kHighlights, kCount };

/// How a step becomes a value: factor^(step - zero) (kGeometric), a place in `table` (kTable), a number of steps from the middle (kWarm), a place in the named steps (kNamed)
enum Kind : int { kGeometric, kTable, kWarm, kNamed };

struct Setting {
    const char* name;   // (the row's name, the log's and the screen's)
    const char* key;    // (the options file's key: the menu's own rule, the row's name lower case with underscores (ini_key), so the row keeps it wherever it sits; tests/test_rt_look.py pins it)
    const char* env;    // (the switch that sets it for one run, nullptr none; a switch #727 or another part reads too is named in the docs)
    int lo, hi, def;    // (the steps, and the one a start without a switch or file is)
    Kind kind;
    float factor;       // (kGeometric)
    int zero;           // (kGeometric: the step of x1; kWarm: the step of 0)
    const float* table; // (kTable: hi + 1 values)
    const char* prefix;
    const char* suffix; // (the text of a value: prefix, the number, suffix)
    const char* where;  // (what it applies to: the docs' column)
};

inline constexpr float kSoftTable[] = {0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f};
inline constexpr float kAoTable[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f};
inline constexpr float kBounceTable[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f};
constexpr float kReachFactor = 1.259921f;   // (2^(1/3): three steps double the reach, x0.25 to x4 in the 6 steps either side of x1)

/// The settings in menu order. The defaults are the owner's, chosen by eye on 2026-11-16 in the final picture with the deferred lantern light and its highlights, in the Market, Kakariko and Hyrule
/// Field by night and day, and not measured: the Lantern light x0.328 (step 13, 1.25^-5; it replaced x0.21, chosen before the highlights and the normal maps were in the light) and the Window
/// light x2.44 (step 14, 1.25^4); the rest are #727's own values, the owner having tried them and left them
inline constexpr Setting kSettings[kCount] = {
    {"Lantern light", "lantern_light", "RX_VK_RT_EMITTER_GAIN", 0, 36, 13, kGeometric, 1.25f, 18, nullptr, "x", "", "the emitter lights of kinds bulb, glass and pane: their colour"},
    {"Window light", "window_light", "RX_VK_RT_LOOK_WINDOW", 0, 41, 14, kGeometric, 1.25f, 10, nullptr, "x", "", "the emitter lights of kind window: their colour (times the lantern light's) and their range"},
    {"Light reach", "light_reach", "RX_VK_RT_LOOK_REACH", 0, 12, 6, kGeometric, kReachFactor, 6, nullptr, "x", "", "the range of every emitter light"},
    {"Light warmth", "light_warmth", "RX_VK_RT_LOOK_WARMTH", 0, 16, 8, kWarm, 0.0f, 8, nullptr, "", "", "the colour of every emitter light, its luminance kept"},
    {"Sun shadow softness", "sun_shadow_softness", "RX_VK_RT_SUN_SOFT", 0, 7, 3, kTable, 0.0f, 0, kSoftTable, "", " deg", "the mask part's SUN_SOFT: the sun's angular radius, the penumbra's width"},
    {"Sun shadow smoothing", "sun_shadow_smoothing", nullptr, 0, 3, 2, kNamed, 0.0f, 0, nullptr, "", "", "the mask part's FILTER and HISTORY together"},
    {"Ambient occlusion strength", "ambient_occlusion_strength", "RX_VK_RT_AO_STRENGTH", 0, 8, 4, kTable, 0.0f, 0, kAoTable, "x", "", "the mask part's AO_STRENGTH"},
    {"Bounce light strength", "bounce_light_strength", "RX_VK_RT_GI_STRENGTH", 0, 8, 4, kTable, 0.0f, 0, kBounceTable, "x", "", "global illumination's strength"},
    {"Highlights", "highlights", "RX_VK_RT_DI_SPECULAR", 0, 20, 10, kGeometric, 1.25f, 10, nullptr, "x", "", "the lantern lights' specular strength against the diffuse term's: the deferred pass (vk_rt_di.cpp), under the control file's dispec="},
};

/// The named steps of Sun shadow smoothing: #727's FILTER (a-trous steps, 2) and HISTORY (frames joined, 12; 1 none)
struct Smooth {
    const char* name;
    float filter, history;
};
inline constexpr Smooth kSmooth[4] = {{"Off", 0.0f, 1.0f}, {"Light", 1.0f, 6.0f}, {"Normal", 2.0f, 12.0f}, {"Strong", 3.0f, 24.0f}};

inline int clamped(int id, int step) { return std::clamp(step, kSettings[id].lo, kSettings[id].hi); }

/// What a step means: the factor, the table's number, the steps from neutral, or the named step's place
inline float value(int id, int step) {
    const Setting& s = kSettings[id];
    const int k = clamped(id, step);
    switch (s.kind) {
    case kGeometric: return k == s.zero ? 1.0f : static_cast<float>(std::pow(static_cast<double>(s.factor), k - s.zero));
    case kTable: return s.table[k];
    case kWarm: return static_cast<float>(k - s.zero);
    case kNamed: return static_cast<float>(k);
    }
    return 1.0f;
}

/// A step's text: "x0.64", "0.5 deg", "Strong", "Warm 3"
inline const char* text(int id, int step) {
    static char buf[kCount][24];
    const Setting& s = kSettings[id];
    char* b = buf[id];
    const int k = clamped(id, step);
    if (s.kind == kNamed) std::snprintf(b, sizeof buf[0], "%s", kSmooth[k].name);
    else if (s.kind == kWarm) {
        const int w = k - s.zero;
        if (w == 0) std::snprintf(b, sizeof buf[0], "Neutral");
        else std::snprintf(b, sizeof buf[0], "%s %d", w > 0 ? "Warm" : "Cool", w > 0 ? w : -w);
    } else std::snprintf(b, sizeof buf[0], "%s%.3g%s", s.prefix, static_cast<double>(value(id, k)), s.suffix);
    return b;
}
template <int Id>
const char* row_text(int step) { return text(Id, step); }

/// The step a switch's text asks for (the nearest by ratio for a factor, by distance for a table, whole steps for the warmth); false for none or a bad one
inline bool step_from_env(int id, const char* text_in, int* step) {
    if (!text_in || !*text_in) return false;
    const Setting& s = kSettings[id];
    char* end = nullptr;
    const double v = std::strtod(text_in, &end);
    if (end == text_in || !std::isfinite(v)) return false;
    if (s.kind == kNamed) return false;
    if (s.kind == kWarm) return *step = clamped(id, s.zero + static_cast<int>(std::lround(v))), true;
    if (s.kind == kGeometric) {
        if (!(v > 0.0)) return *step = s.lo, v == 0.0;
        return *step = clamped(id, static_cast<int>(std::lround(std::log(v) / std::log(static_cast<double>(s.factor)))) + s.zero), true;
    }
    int best = s.lo;
    for (int i = s.lo; i <= s.hi; i++)
        if (std::fabs(static_cast<double>(s.table[i]) - v) < std::fabs(static_cast<double>(s.table[best]) - v)) best = i;
    return *step = best, true;
}

/// One step down (dir < 0) or up, stopping at the ends
inline int stepped(int id, int step, int dir) { return clamped(id, clamped(id, step) + (dir < 0 ? -1 : 1)); }
/// The setting the select key moves to
inline int next_setting(int id) { return (id + 1) % kCount; }
/// The defaults, as opts.rt_look starts
inline void defaults(int* steps) {
    for (int i = 0; i < kCount; i++) steps[i] = kSettings[i].def;
}

/// The on-screen line and the log's: "Lantern light x0.328"
inline void line(int id, int step, char* out, size_t n) { std::snprintf(out, n, "%s %s", kSettings[id].name, text(id, step)); }
constexpr int64_t kNoticeNs = 2500000000LL;   // (how long the line stays after a key)

/// For the log: whether a setting's step is not the one seen at the call before (the first call: told once)
inline bool changed(int id, int step) {
    static int seen[kCount];
    static bool had[kCount];
    const int now = clamped(id, step);
    const bool differs = !had[id] || seen[id] != now;
    seen[id] = now, had[id] = true;
    return differs;
}

// ---- the lights' warmth: a shift of the colour along the blackbody curve, its luminance kept ----------------------------------------------------------------

constexpr float kNeutralKelvin = 6500.0f, kMiredStep = 12.0f;
/// The blackbody's colour temperature a warmth step stands for: the neutral's mired (1e6 / K) plus kMiredStep a step (warm: more mired, a lower temperature), 1700 to 25000 K
inline float kelvin_of(int warmth) {
    const float mired = 1.0e6f / kNeutralKelvin + kMiredStep * static_cast<float>(warmth);
    return std::clamp(1.0e6f / std::max(mired, 40.0f), 1700.0f, 25000.0f);
}
/// The blackbody's linear sRGB (Kim et al.'s Planckian locus in xy, Y = 1; each channel at least 0.01)
inline void blackbody(float kelvin, float rgb[3]) {
    const double t = static_cast<double>(std::clamp(kelvin, 1667.0f, 25000.0f)), t2 = t * t, t3 = t2 * t;
    const double x = t <= 4000.0 ? -0.2661239e9 / t3 - 0.2343589e6 / t2 + 0.8776956e3 / t + 0.179910 : -3.0258469e9 / t3 + 2.1070379e6 / t2 + 0.2226347e3 / t + 0.240390;
    const double x2 = x * x, x3 = x2 * x;
    const double y = t <= 2222.0   ? -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683
                     : t <= 4000.0 ? -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867
                                   : 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
    const double X = x / y, Y = 1.0, Z = (1.0 - x - y) / y;
    const double r = 3.2406 * X - 1.5372 * Y - 0.4986 * Z, g = -0.9689 * X + 1.8758 * Y + 0.0415 * Z, b = 0.0557 * X - 0.2040 * Y + 1.0570 * Z;
    rgb[0] = std::max(0.01f, static_cast<float>(r)), rgb[1] = std::max(0.01f, static_cast<float>(g)), rgb[2] = std::max(0.01f, static_cast<float>(b));
}
inline float luminance(const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
/// A colour moved by `warmth` steps: multiplied by the blackbody at its temperature over the neutral's, then scaled so its luminance is what it was. Step 0 changes nothing
inline void tint(float c[3], int warmth) {
    if (warmth == 0) return;
    float a[3], n[3];
    blackbody(kelvin_of(warmth), a), blackbody(kNeutralKelvin, n);
    float out[3];
    for (int i = 0; i < 3; i++) out[i] = c[i] * a[i] / n[i];
    const float before = luminance(c), after = luminance(out);
    const float k = after > 0.0f ? before / after : 1.0f;
    for (int i = 0; i < 3; i++) c[i] = out[i] * k;
}

// ---- what each part asks ----------------------------------------------------------------------------------------------------------------------------------

/// What the emitter lights take (vk_rt_emitters.cpp, rt_light_grid.h): the identity by default
struct EmitterValues {
    float lantern = 1.0f, window = 1.0f, reach = 1.0f;
    int warmth = 0;
};
inline EmitterValues emitter_values(const int* steps) {
    EmitterValues v;
    v.lantern = value(kLantern, steps[kLantern]), v.window = value(kWindow, steps[kWindow]), v.reach = value(kReach, steps[kReach]);
    v.warmth = static_cast<int>(value(kWarmth, steps[kWarmth]));
    return v;
}
inline bool same_ranges(const EmitterValues& a, const EmitterValues& b) { return a.window == b.window && a.reach == b.reach; }

/// The mask part's values from the rows: a negative one is "the row is at its default: leave #727's value" (and the switches and the tune file are over a row)
struct MaskValues {
    float ao_strength = -1.0f, sun_soft = -1.0f, filter = -1.0f, history = -1.0f;
};
inline MaskValues mask_values(const int* steps) {
    MaskValues m;
    if (steps[kAo] != kSettings[kAo].def) m.ao_strength = value(kAo, steps[kAo]);
    if (steps[kSunSoft] != kSettings[kSunSoft].def) m.sun_soft = value(kSunSoft, steps[kSunSoft]);
    if (steps[kSunSmooth] != kSettings[kSunSmooth].def) {
        const Smooth& s = kSmooth[clamped(kSunSmooth, steps[kSunSmooth])];
        m.filter = s.filter, m.history = s.history;
    }
    return m;
}
/// The global illumination's strength: its own (the switch's or the control file's, `named`) wins; else the row's when it is not at its default; else its own
inline float gi_strength(const int* steps, float own, bool named) {
    if (named || steps[kBounce] == kSettings[kBounce].def) return own;
    return value(kBounce, steps[kBounce]);
}

}  // namespace mkwvk::rt::look
