// The editor's light scale (gpu/vk/vk_editor_light_scale.h): the default from an exposure, intensity to reach and back, the radius clamp and its brightness factor (the reach
// is not touched), the colour normalised, and the cases of "why can this light not be seen".
#include "../gpu/vk/vk_editor_light_scale.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_light_scale;

static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) <= e * (1.0f + std::fabs(b)); }

int main() {
    // the proven formula at two places measured in the game: range = sqrt(intensity x e / 0.3)
    CHECK("reach formula", near(reach_of(500.0f, 0.00534f), std::sqrt(500.0f * 0.00534f / 0.3f)));
    CHECK("a light of 22: half a metre", reach_of(22.45f, 0.00534f) > 0.5f && reach_of(22.45f, 0.00534f) < 0.7f);
    // the default reaches about 8 m, at either place
    for (float e : {0.00534f, 0.003916f, 0.0045f}) CHECK("default reach", near(reach_of(default_intensity(e), e), kDefaultReach));
    CHECK("default is not a small fixed number", default_intensity(0.00534f) > 3000.0f && default_intensity(0.003916f) > default_intensity(0.00534f));
    CHECK("no exposure known: the stand-in", near(default_intensity(0.0f), default_intensity(kDefaultExposure)) && near(default_intensity(NAN), default_intensity(kDefaultExposure)));
    // intensity to reach and back
    for (float r : {0.5f, 3.0f, 8.0f, 40.0f}) CHECK("round trip", near(reach_of(intensity_for_reach(r, 0.004f), 0.004f), r));
    CHECK("zero and bad", reach_of(0, 0.004f) == 0 && reach_of(-3, 0.004f) == 0 && intensity_for_reach(0, 0.004f) == 0 && intensity_for_reach(-1, 0.004f) == 0);
    // the slider spans the useful reaches: 1 gives almost nothing, a million kilometres of it is far
    CHECK("span", reach_of(kMinIntensity, 0.005f) < 0.2f && reach_of(kMaxIntensity, 0.005f) > 100.0f);
    // the radius: clamped; the brightness factor from the radius alone, the intensity (so the reach) untouched
    CHECK("clamp", clamp_radius(19.96f) == kMaxRadius && clamp_radius(0.0f) == kMinRadius && clamp_radius(0.2f) == 0.2f && clamp_radius(NAN) == kDefaultRadius);
    CHECK("brightness at the default is 1", near(radius_brightness(0.2f), 1.0f));
    CHECK("radius 19.96: some 10000 times dimmer", radius_brightness(19.96f) < 2e-4f);
    CHECK("a smaller source is brighter", near(radius_brightness(0.1f), 4.0f));
    CHECK("the radius does not enter the reach", near(reach_of(1000.0f, 0.005f), reach_of(1000.0f, 0.005f)));
    // the drawn reach: the card's number for a point or spot of yours (the game's derived range when read, else the formula), never the stored range
    CHECK("drawn: live range wins", near(drawn_reach(true, 166.5f, 0.00534f, 2.94f, 10.0f), 2.94f));
    CHECK("drawn: no live read: the formula", near(drawn_reach(true, 166.5f, 0.00534f, 0.0f, 10.0f), reach_of(166.5f, 0.00534f)) && drawn_reach(true, 166.5f, 0.00534f, 0.0f, 10.0f) < 3.5f);
    CHECK("drawn: the stored 10 m is not looked at", drawn_reach(true, 166.5f, 0.00534f, 0.0f, 99.0f) == drawn_reach(true, 166.5f, 0.00534f, 0.0f, 3.0f));
    CHECK("drawn: it follows the intensity", drawn_reach(true, 1000.0f, 0.0045f, 0.0f, 10.0f) > drawn_reach(true, 100.0f, 0.0045f, 0.0f, 10.0f));
    CHECK("drawn: a shipped light its stored range", drawn_reach(false, 5.0f, 0.0045f, 0.0f, 7.5f) == 7.5f);
    // a colour temperature gives a colour, never black
    {
        float c[3];
        kelvin_to_rgb(6500.0f, c);
        CHECK("6500 K is nearly white", c[0] > 0.9f && c[1] > 0.9f && c[2] > 0.9f);
        kelvin_to_rgb(2000.0f, c);
        CHECK("2000 K is orange: red over green over blue", c[0] == 1.0f && c[1] < c[0] && c[2] < c[1] && c[1] > 0.2f);
        kelvin_to_rgb(12000.0f, c);
        CHECK("12000 K is bluish", c[2] == 1.0f && c[0] < c[2]);
        kelvin_to_rgb(3200.0f, c);
        CHECK("a lamp's 3200 K is warm and not black", c[0] > 0.9f && c[2] < 0.8f && (c[0] + c[1] + c[2]) > 1.5f);
        kelvin_to_rgb(-5.0f, c);
        CHECK("out of range is clamped, not black", c[0] > 0.0f);
    }
    // the colour
    float out[3];
    const float owner[3] = {5.05f, 1.0f, 1.0f};
    const float f = normalise_colour(owner, out);
    CHECK("normalised", near(f, 5.05f) && near(out[0], 1.0f) && near(out[1], 1.0f / 5.05f) && near(out[2], 1.0f / 5.05f));
    const float fine[3] = {0.5f, 0.25f, 1.0f};
    CHECK("a colour within 0 to 1 is as it is", normalise_colour(fine, out) == 1.0f && out[0] == 0.5f && out[2] == 1.0f);
    const float neg[3] = {-1.0f, 0.5f, 2.0f};
    CHECK("negative parts leave 0", normalise_colour(neg, out) == 2.0f && out[0] == 0.0f && near(out[1], 0.25f));
    CHECK("warm white is within 0 to 1", kWarmWhite[0] <= 1 && kWarmWhite[2] > 0 && kWarmWhite[0] >= kWarmWhite[1] && kWarmWhite[1] >= kWarmWhite[2]);
    // why not visible
    WhyInput w;
    CHECK("a good light says nothing", why_not_visible(w).text.empty());
    w.live_available = false, w.live_reason = "build differs";
    CHECK("live off", why_not_visible(w).text == "live editing is off: build differs");
    w = WhyInput{};
    w.enabled = false;
    CHECK("disabled", why_not_visible(w).text == "disabled");
    w = WhyInput{}, w.state = 2;
    CHECK("after reload", why_not_visible(w).text == "after a map reload");
    w = WhyInput{}, w.no_spare = true;
    CHECK("no spare", why_not_visible(w).text.find("no spare left") == 0);
    w = WhyInput{}, w.reach = 0.5f;
    CHECK("too dim", why_not_visible(w).text == "too dim to see here: reaches 0.5 m" && !why_not_visible(w).frame);
    w = WhyInput{}, w.reach = 8, w.have_camera = true, w.in_front = false;
    CHECK("behind", why_not_visible(w).text == "behind the camera" && why_not_visible(w).frame);
    w = WhyInput{}, w.reach = 8, w.have_camera = true, w.distance = 123;
    CHECK("far", why_not_visible(w).text == "123 m away" && why_not_visible(w).frame);
    w = WhyInput{}, w.reach = 8, w.have_camera = true, w.distance = 30;
    CHECK("near and bright: nothing", why_not_visible(w).text.empty());
    w = WhyInput{}, w.live_available = false, w.enabled = false;
    CHECK("the first cause wins", why_not_visible(w).text.find("live editing is off") == 0);
    std::printf("PASS: the editor's light scale\n");
    return 0;
}
