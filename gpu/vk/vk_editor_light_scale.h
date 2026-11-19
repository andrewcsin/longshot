// The map editor's light values on a scale a person can use, the pure part. The proven mapping (host/map_lights_units.h, docs/map-data.md "What the feed writes"): the game derives a light's
// range from its INTENSITY alone, range = sqrt(intensity x e / 0.3) with e the light block's exposure scale (0.00534 at one place, 0.003916 at another: it differs by place);
// the record's colour is intensity x e x c / luma(c), divided by the source radius squared for a point. So: the reach follows the intensity and nothing else; the radius changes
// only how bright a point is inside that reach; and the colour's own size has no effect at all (the game divides it by its luma). tests/test_editor_light_scale.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace mkwvk::editor_light_scale {

constexpr float kDefaultExposure = 0.0045f;   // used until the module has read one: between the two places measured
constexpr float kDefaultReach = 15.0f;        // a new light reaches about this far where it is placed (8 m was not plainly visible in daylight from 25 m: seen in the game)
constexpr float kDefaultRadius = 0.2f;        // a new light's source radius, metres
constexpr float kMinRadius = 0.02f, kMaxRadius = 2.0f;
constexpr float kMinIntensity = 1.0f, kMaxIntensity = 1.0e6f;   // the slider's span (a typed number may leave it)
constexpr float kTooDimReach = 1.0f;          // a light that reaches less than this far is too dim to see
constexpr float kFarMetres = 80.0f;
constexpr float kWarmWhite[3] = {1.0f, 0.86f, 0.66f};

inline float safe_exposure(float e) { return e > 1e-6f && std::isfinite(e) ? e : kDefaultExposure; }

/// The range the game derives from an intensity
inline float reach_of(float intensity, float exposure) {
    return intensity > 0.0f && std::isfinite(intensity) ? std::sqrt(intensity * safe_exposure(exposure) / 0.3f) : 0.0f;
}
/// The colour a colour temperature gives (Kelvin, 1000 to 40000), as a linear-ish RGB within 0 to 1 (Tanner Helland's fit of the black-body colour, the largest part 1): what a light of the game
/// that takes its colour from a temperature shows as its colour, instead of black
inline void kelvin_to_rgb(float kelvin, float out[3]) {
    const float t = std::min(40000.0f, std::max(1000.0f, kelvin)) / 100.0f;
    float r, g, b;
    r = t <= 66.0f ? 255.0f : 329.698727446f * std::pow(t - 60.0f, -0.1332047592f);
    g = t <= 66.0f ? 99.4708025861f * std::log(t) - 161.1195681661f : 288.1221695283f * std::pow(t - 60.0f, -0.0755148492f);
    b = t >= 66.0f ? 255.0f : (t <= 19.0f ? 0.0f : 138.5177312231f * std::log(t - 10.0f) - 305.0447927307f);
    const float c[3] = {r, g, b};
    for (int i = 0; i < 3; i++) out[i] = std::min(1.0f, std::max(0.0f, c[i] / 255.0f));
}

/// The reach a light is DRAWN to, the same number the card shows as "reaches about N m": for a point or a spot the user made, the game's derived range when it can be read (`live_range` > 0),
/// else the formula from the intensity and the exposure; the stored `range` (a file's old number, never used by the game for these) is not looked at. Any other light: its stored range
inline float drawn_reach(bool user_point_or_spot, float intensity, float exposure, float live_range, float stored_range) {
    if (!user_point_or_spot) return stored_range > 0 ? stored_range : 0.0f;
    if (live_range > 0 && std::isfinite(live_range)) return live_range;
    return reach_of(intensity, exposure);
}

/// The intensity that gives a reach (the inverse)
inline float intensity_for_reach(float reach, float exposure) { return reach > 0.0f && std::isfinite(reach) ? 0.3f * reach * reach / safe_exposure(exposure) : 0.0f; }
/// A new light's intensity: about 15 m of reach at the present exposure
inline float default_intensity(float exposure) { return intensity_for_reach(kDefaultReach, exposure); }

inline float clamp_radius(float r) { return !(r == r) ? kDefaultRadius : std::min(kMaxRadius, std::max(kMinRadius, r)); }
/// How bright a point is next to the default source, from the radius alone: (0.2 / r)^2. The intensity (and so the reach) is not touched: scaling it to hold the
/// brightness would change the reach, because the reach is derived from the intensity
inline float radius_brightness(float radius) { const float r = std::max(radius, 1e-4f); return (kDefaultRadius / r) * (kDefaultRadius / r); }

/// A colour as the picker shows it: components within 0 to 1 (divided by the largest when one is above 1). The factor is returned for the note only: it has no effect in the game
inline float normalise_colour(const float in[3], float out[3]) {
    float m = std::max(in[0], std::max(in[1], in[2]));
    if (!(m > 1.0f)) {
        for (int i = 0; i < 3; i++) out[i] = std::min(1.0f, std::max(0.0f, in[i]));
        return 1.0f;
    }
    for (int i = 0; i < 3; i++) out[i] = std::max(0.0f, in[i]) / m;
    return m;
}

/// Why a light the user made may not be seen. The inputs are what the panel knows; the answer is one line ("" when nothing is wrong) and whether to offer "Frame it"
struct WhyInput {
    bool live_available = true;
    std::string live_reason;
    bool enabled = true;
    int state = 0;           // 0 live, 1 off (disabled), 2 after a map reload, 3 after a restart, 4 not shown (data only), 5 checking
    bool no_spare = false;   // every spare of its kind is taken
    float reach = -1;        // metres, the game's derived range; < 0: not known
    bool have_camera = false, in_front = true;
    float distance = 0;      // from the camera to the light
};
struct Why {
    std::string text;
    bool frame = false;
};
inline Why why_not_visible(const WhyInput& w) {
    Why out;
    char t[200];
    if (!w.live_available) return out.text = "live editing is off: " + w.live_reason, out;
    if (!w.enabled || w.state == 1) return out.text = "disabled", out;
    if (w.state == 4) return out.text = "not shown in the game (data only)", out;
    if (w.no_spare) return out.text = "no spare left: delete a light of yours or reload the map", out;
    if (w.state == 2) return out.text = "after a map reload", out;
    if (w.state == 3) return out.text = "after a restart of the game", out;
    if (w.reach >= 0 && w.reach < kTooDimReach) {
        std::snprintf(t, sizeof t, "too dim to see here: reaches %.1f m", (double)w.reach);
        return out.text = t, out;
    }
    if (w.have_camera && !w.in_front) return out.text = "behind the camera", out.frame = true, out;
    if (w.have_camera && w.distance > kFarMetres) {
        std::snprintf(t, sizeof t, "%.0f m away", (double)w.distance);
        return out.text = t, out.frame = true, out;
    }
    return out;
}

}  // namespace mkwvk::editor_light_scale
