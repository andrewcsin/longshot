// The guide buffers' rules (gpu/vk/rt_guide_policy.h), run on invented values. tests/test_rt_guides.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_guide_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace gd = mkwvk::rt_guide;

static bool near(float a, float b, float tol = 1e-5f) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }

int main() {
    // the flags byte: five bits, kept exactly by an RGBA8 UNORM alpha
    CHECK("the bits are distinct", (gd::kFlagShading | gd::kFlagAlbedo | gd::kFlagF0Fixed | gd::kFlagOrderGuess | gd::kFlagF0Read) == gd::kFlagKnown && gd::kFlagKnown == 31);
    for (uint32_t f = 0; f < 256; f++) CHECK("a flags byte survives the format", gd::flags_of_alpha(gd::flags_to_alpha(f)) == f);
    CHECK("flags 0 is no guide", gd::kind_of(0) == gd::Kind::kNone && !gd::usable(0) && gd::flags_to_alpha(0) == 0.0f);
    CHECK("the kinds", gd::kind_of(gd::kFlagShading) == gd::Kind::kShadingOnly && gd::kind_of(gd::kFlagShading | gd::kFlagAlbedo) == gd::Kind::kFull && gd::kind_of(gd::kFlagAlbedo) == gd::Kind::kNone);
    CHECK("the deferred pass takes normal, roughness and albedo", gd::usable(3) && gd::usable(7) && gd::usable(27) && !gd::usable(1) && !gd::usable(2) && !gd::usable(5));
    CHECK("an alpha out of range is held", gd::flags_of_alpha(-1.0f) == 0 && gd::flags_of_alpha(2.0f) == 255);
    // the views' display encode and the normal-map detail's range
    CHECK("the view's gamma", gd::kViewGamma == 2.2f && gd::view_gamma_from(nullptr) == 2.2f && gd::view_gamma_from("1") == 1.0f && gd::view_gamma_from("0.5") == 2.2f && gd::view_gamma_from("9") == 2.2f);
    CHECK("a normal's 0.5 grey written to the linear colour comes out as 0.5 after the display's encode", near(std::pow(std::pow(0.5f, gd::kViewGamma), 1.0f / gd::kViewGamma), 0.5f));
    CHECK("the detail's white", gd::detail_white_from(nullptr) == 30.0f && gd::detail_white_from("45") == 45.0f && gd::detail_white_from("0") == 30.0f);
    CHECK("the detail's value: flat 0, white at the white angle, clamped", gd::detail_value(0.0f, 30.0f) == 0.0f && near(gd::detail_value(0.5235988f, 30.0f), 1.0f, 1e-4f) && near(gd::detail_value(0.2617994f, 30.0f), 0.5f, 1e-4f) &&
                                                                         gd::detail_value(2.0f, 30.0f) == 1.0f);
    // the sets
    CHECK("the set after the others'", gd::set_index(false, 0, 0) == 1 && gd::set_index(true, 0, 0) == 2 && gd::set_index(true, 2, 3) == 4 && gd::set_index(false, 0, 1) == 2);
    CHECK("sets fit", gd::sets_fit(4, 5) && !gd::sets_fit(4, 4) && gd::sets_fit(0, 1));
    // the switch and the way
    CHECK("guides: the switch over the consumer", gd::guides_from(nullptr, true) && !gd::guides_from(nullptr, false) && !gd::guides_from("0", true) && gd::guides_from("1", false));
    CHECK("the highlights' strength", gd::specular_from(nullptr) == 1.0f && gd::specular_from("0") == 0.0f && gd::specular_from("4") == 4.0f && gd::specular_from("17") == 1.0f);
    CHECK("the way", gd::way_of(gd::ask_from(nullptr), true) == gd::Way::kDeferred && gd::way_of(gd::ask_from("inject"), true) == gd::Way::kInject && gd::way_of(gd::ask_from("deferred"), false) == gd::Way::kInject);
    CHECK("the way's names", !std::strcmp(gd::way_name(gd::Way::kDeferred), "deferred") && !std::strcmp(gd::way_name(gd::Way::kInject), "inject"));
    // the environment BRDF: the fit's own corners (a smooth surface head-on takes F0 whole, a rough grazing one very little)
    float scale = 0.0f, bias = 0.0f;
    gd::env_brdf(1.0f, 0.0f, &scale, &bias);
    CHECK("smooth, head-on: scale near 1, bias near 0", scale > 0.98f && scale <= 1.0f && bias >= 0.0f && bias < 0.02f);
    gd::env_brdf(1.0f, 1.0f, &scale, &bias);
    CHECK("rough, head-on: the fit's values (about 0.45 and a little under 0: the fit is a fit)", scale > 0.3f && scale < 0.6f && std::fabs(bias) < 0.05f);
    gd::env_brdf(0.05f, 0.3f, &scale, &bias);
    CHECK("grazing: the bias takes over", bias > 0.1f && scale < 0.8f);
    CHECK("specular albedo of F0 0 is the bias, of F0 1 at most 1", near(gd::specular_albedo(0.0f, 0.7f, 0.4f), [] { float s, b; gd::env_brdf(0.7f, 0.4f, &s, &b); return b; }()) &&
                                                                    gd::specular_albedo(1.0f, 0.7f, 0.4f) <= 1.0f && gd::specular_albedo(0.04f, 1.0f, 0.0f) > 0.04f);
    CHECK("it rises with F0", gd::specular_albedo(0.5f, 0.8f, 0.3f) > gd::specular_albedo(0.04f, 0.8f, 0.3f));
    // the coverage colours (rt_guide_view.comp has the same table)
    CHECK("sky wins", gd::cover_of(0, true) == gd::kCoverSky && gd::cover_of(31, true) == gd::kCoverSky);
    CHECK("none", gd::cover_of(0, false) == gd::kCoverNone && gd::cover_of(2, false) == gd::kCoverNone);
    CHECK("shading only", gd::cover_of(1, false) == gd::kCoverShadingOnly && gd::cover_of(5, false) == gd::kCoverShadingOnly);
    CHECK("full, F0 the constant", gd::cover_of(7, false) == gd::kCoverFull && gd::cover_of(15, false) == gd::kCoverFullGuess);
    CHECK("full, a material's F0", gd::cover_of(19, false) == gd::kCoverFullMaterial && gd::cover_of(27, false) == gd::kCoverFullMaterial && gd::cover_of(3, false) == gd::kCoverFullApprox &&
                                   gd::cover_of(11, false) == gd::kCoverFullApprox);
    float c[3];
    gd::cover_colour(gd::kCoverNone, c);
    CHECK("no guide is magenta", c[0] == 1.0f && c[1] == 0.0f && c[2] == 1.0f);
    gd::cover_colour(gd::kCoverFull, c);
    CHECK("everything is green", c[0] == 0.0f && c[1] > 0.5f && c[2] == 0.0f);
    gd::cover_colour(gd::kCoverShadingOnly, c);
    CHECK("normal and roughness only is yellow", c[0] == 1.0f && c[1] > 0.5f && c[2] == 0.0f);
    CHECK("the F0 view's scale shows 0.04 as 0.4", near(0.04f * gd::kF0ViewScale, 0.4f));
    // the status line
    gd::Counts counts;
    counts.modules = 46412, counts.full = 18665, counts.shading = 3372, counts.none = 990, counts.order_guess = 4562, counts.material_f0 = 3484;
    const std::string line = gd::status_line(true, 2560, 1440, counts, "no diffuse environment lookup: 848", 1500, 12, 40);
    CHECK("the line starts as the log's", line.rfind("vk: rt guides: on, 2560x1440; programs: 46412 modules read, 18665 with every guide (4562 of them with the albedo's channel order a guess, 3484 with a material's F0), ", 0) == 0);
    CHECK("the line has the counts", line.find("3372 with the normal and roughness only, 990 with none (no diffuse environment lookup: 848)") != std::string::npos &&
                                     line.find("1500 lit draws with the guides, 12 with the no-guide set") != std::string::npos && line.find("40 lit draws of a program with none") != std::string::npos);
    CHECK("an empty reason is a dash", gd::status_line(false, 0, 0, counts, "", 0, 0, 0).find("(-)") != std::string::npos);
    std::puts("ok");
    return 0;
}
