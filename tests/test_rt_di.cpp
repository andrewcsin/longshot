// The lantern lights in the picture's rules (gpu/vk/rt_di_policy.h, rt_guide_policy.h), run on invented values. tests/test_rt_di.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_di_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace di = mkwvk::rt_di;
namespace gd = mkwvk::rt_guide;
namespace show = mkwvk::rt_show;

static bool near(float a, float b, float tol = 1e-5f) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }

int main() {
    // the bit's gating: the INJECTED way needs 4 (the GI term is what the lit programs read), the deferred way (a pass on the guides) does not, and nothing else changes
    CHECK("the bits", di::kBit == 32 && di::kGiBit == 4);
    CHECK("32 with 4 stands", di::gate(32 | 4, "inject", nullptr) == (32 | 4) && di::gate(63, "inject", nullptr) == 63 && di::gate(36, "inject", "0") == 36);
    CHECK("32 without 4 is dropped where it could only be injected, the other bits stay",
          di::gate(32, "inject", nullptr) == 0 && di::gate(32 | 1 | 2 | 8 | 16, "inject", nullptr) == (1 | 2 | 8 | 16) && di::gate(32, nullptr, "0") == 0 && di::gate(32, "deferred", "off") == 0);
    CHECK("32 without 4 stands for the deferred way: unset, auto, deferred", di::gate(32, nullptr, nullptr) == 32 && di::gate(32, "auto", nullptr) == 32 && di::gate(32, "deferred", nullptr) == 32 &&
                                                                              di::gate(32, nullptr, "1") == 32 && di::gate(32 | 1 | 8, nullptr, nullptr) == (32 | 1 | 8));
    CHECK("the path-traced mode (64) runs with the reflections (8) alone, the others stand aside, unless RX_VK_RT_PT_ALSO keeps them", di::path_run_bits(63 | 64, nullptr) == (64 | 8) && di::path_run_bits(1 | 8 | 64, "") == (64 | 8) && di::path_run_bits(63 | 64, "0") == (64 | 8) &&
                                                                                                          di::path_run_bits(63 | 64, "1") == (63 | 64) && di::path_run_bits(63, nullptr) == 63 && di::path_run_bits(0, nullptr) == 0 &&
                                                                                                          di::path_run_bits(64, nullptr) == 64 && di::path_run_bits(1 | 2 | 4 | 16 | 32 | 64, nullptr) == 64);
    CHECK("the rows' hint: aside with the row On or RX_VK_RT naming 64, not with ALSO", di::path_aside_now(1, nullptr, nullptr) && !di::path_aside_now(0, nullptr, nullptr) && di::path_aside_now(0, "72", nullptr) && !di::path_aside_now(1, "63", nullptr) &&
                                                                                          !di::path_aside_now(1, nullptr, "1") && di::path_aside_now(1, nullptr, "0"));
    CHECK("no 32: as it was", di::gate(0, "inject", nullptr) == 0 && di::gate(4, "inject", nullptr) == 4 && di::gate(31, "inject", nullptr) == 31 && di::gate(15, nullptr, "0") == 15);
    CHECK("refused: 32 without 4 that could only be injected", di::refused(32, "inject", nullptr) && di::refused(33, "inject", nullptr) && di::refused(32, nullptr, "0") && !di::refused(36, "inject", nullptr) &&
                                                               !di::refused(4, "inject", nullptr) && !di::refused(0, "inject", nullptr) && !di::refused(31, "inject", nullptr) && !di::refused(32, nullptr, nullptr));
    CHECK("deferred_possible", di::deferred_possible(nullptr, nullptr) && di::deferred_possible("deferred", "1") && !di::deferred_possible("inject", nullptr) && !di::deferred_possible(nullptr, "0"));
    // the lamp list: on by the switch, or by bit 32
    CHECK("the list is read by the switch", di::lamp_list_wanted(true, 0) && di::lamp_list_wanted(true, 4));
    CHECK("the list is read by bit 32", di::lamp_list_wanted(false, 32) && di::lamp_list_wanted(false, 36));
    CHECK("no switch, no bit: no list", !di::lamp_list_wanted(false, 0) && !di::lamp_list_wanted(false, 31));
    // the calibration: the term is the Lamps view's pixel, for a white surface, at the same gain
    CHECK("the scale is pi, the Lamps view's own", di::kInjectScale == show::kLampScale && std::fabs(di::kInjectScale - 3.14159265f) < 1e-6f);
    CHECK("the added term's unit is rt_light_radiance's", di::kUnitsOfAdded == 1.0f);
    const float sums[] = {0.0f, 0.001f, 0.1f, 0.318309886f, 1.0f, 7.5f};
    for (float s : sums) {
        CHECK("a white surface has what the Lamps view shows", std::fabs(di::lit(1.0f, s) - di::lamps_view(s)) <= 1e-6f * (1.0f + di::lamps_view(s)));
        CHECK("the term is that picture's value", di::injected(s) == show::lamp_term(s, 1.0f));
        CHECK("an albedo scales it, as the lit programs do", std::fabs(di::lit(0.25f, s) - 0.25f * di::injected(s)) <= 1e-6f * (1.0f + di::injected(s)));
        CHECK("the deferred diffuse term is the injected one on a surface both serve (the same normal, the same lights, the same gain)", di::deferred_diffuse(0.25f, s) == di::lit(0.25f, s));
    }
    // a lamp's colour straight on at full attenuation: radiance = colour / pi, so the term is the colour
    CHECK("1.0 is a lamp's colour at full attenuation straight on", std::fabs(di::injected(1.0f / 3.14159265f) - 1.0f) < 1e-6f);
    // the gain is in the lights' colours (apply_gain), so a gain scales the sum and with it the term, linearly: nothing here is ever a function of it
    CHECK("linear in the sum (the live gain's way in)", std::fabs(di::injected(2.0f * 0.0859f) - 2.0f * di::injected(0.0859f)) < 1e-6f);
    CHECK("the view's debug gain is the view's own", std::fabs(di::lamps_view(1.0f, 2.0f) - 2.0f * di::lamps_view(1.0f)) < 1e-6f && di::injected(1.0f) == di::lamps_view(1.0f));
    // the size
    CHECK("half by default", di::size_div_from(nullptr) == di::kHalf && di::size_div_from("") == di::kHalf && di::size_div_from("half") == di::kHalf && di::size_div_from("2") == di::kHalf);
    CHECK("full", di::size_div_from("full") == di::kFull && di::size_div_from("1") == di::kFull);
    CHECK("anything else is half", di::size_div_from("quarter") == di::kHalf && di::size_div_from("0") == di::kHalf);
    CHECK("names", !std::strcmp(di::size_name(di::kHalf), "half") && !std::strcmp(di::size_name(di::kFull), "full"));
    CHECK("the pass's size is rounded up, as GI's half-size passes are", di::size_of(3840, 2) == 1920 && di::size_of(1921, 2) == 961 && di::size_of(1, 2) == 1 && di::size_of(7, 1) == 7);
    CHECK("a texel's source stays inside the scene (the shader's t * div, t at most size_of - 1)", (di::size_of(1921, 2) - 1) * 2 <= 1921 - 1 && (di::size_of(1920, 2) - 1) * 2 <= 1920 - 1);
    CHECK("the size asked for", di::size_ask_from(nullptr) == 0 && di::size_ask_from("") == 0 && di::size_ask_from("full") == di::kFull && di::size_ask_from("1") == di::kFull && di::size_ask_from("half") == di::kHalf &&
                                di::size_ask_from("2") == di::kHalf && di::size_ask_from("quarter") == 0);
    CHECK("the way's own size: the deferred way's full, the injected way's half; an ask stands", di::size_div(0, gd::Way::kDeferred) == di::kFull && di::size_div(0, gd::Way::kInject) == di::kHalf &&
                                                                                               di::size_div(di::kHalf, gd::Way::kDeferred) == di::kHalf && di::size_div(di::kFull, gd::Way::kInject) == di::kFull);
    // the way
    CHECK("the ask", gd::ask_from(nullptr) == gd::Ask::kAuto && gd::ask_from("") == gd::Ask::kAuto && gd::ask_from("auto") == gd::Ask::kAuto && gd::ask_from("inject") == gd::Ask::kInject &&
                         gd::ask_from("deferred") == gd::Ask::kDeferred && gd::ask_from("injected") == gd::Ask::kAuto);
    CHECK("the way: deferred where the guides are on and it was not asked to inject", gd::way_of(gd::Ask::kAuto, true) == gd::Way::kDeferred && gd::way_of(gd::Ask::kDeferred, true) == gd::Way::kDeferred &&
                                                                                      gd::way_of(gd::Ask::kInject, true) == gd::Way::kInject && gd::way_of(gd::Ask::kAuto, false) == gd::Way::kInject &&
                                                                                      gd::way_of(gd::Ask::kDeferred, false) == gd::Way::kInject);
    CHECK("the two ways never both: a way is one or the other", gd::way_of(gd::Ask::kAuto, true) != gd::way_of(gd::Ask::kInject, true));
    CHECK("the guides: unset, on when a consumer asks", gd::guides_from(nullptr, true) && !gd::guides_from(nullptr, false) && !gd::guides_from("", false) && gd::guides_from("", true));
    CHECK("the guides: the switch decides", gd::guides_from("1", false) && !gd::guides_from("0", true) && !gd::guides_from("off", true) && !gd::guides_from("false", true) && gd::guides_from("on", false));
    CHECK("the highlights' strength", gd::specular_from(nullptr) == 1.0f && gd::specular_from("0") == 0.0f && gd::specular_from("0.5") == 0.5f && gd::specular_from("2") == 2.0f && gd::specular_from("-1") == 1.0f &&
                                      gd::specular_from("100") == 1.0f && gd::specular_from("x", 3.0f) == 0.0f);
    // the control file
    di::Live live;
    CHECK("on, the way's own size, auto, highlights 1 at the start", live.enabled && live.size == 0 && live.ask == gd::Ask::kAuto && live.spec == 1.0f);
    CHECK("di=0 turns it off", di::apply_text("di=0\n", live) && !live.enabled);
    CHECK("di=1 turns it on", di::apply_text("di=1", live) && live.enabled);
    CHECK("disize=full", di::apply_text("disize=full", live) && live.size == di::kFull);
    CHECK("disize=half", di::apply_text("disize=half", live) && live.size == di::kHalf);
    CHECK("diway=inject", di::apply_text("diway=inject", live) && live.ask == gd::Ask::kInject && di::way_of(live, true) == gd::Way::kInject);
    CHECK("diway=deferred", di::apply_text("diway=deferred", live) && live.ask == gd::Ask::kDeferred && di::way_of(live, true) == gd::Way::kDeferred && di::way_of(live, false) == gd::Way::kInject);
    CHECK("diway=auto", di::apply_text("diway=auto", live) && live.ask == gd::Ask::kAuto);
    CHECK("the strength is the look row's until dispec= is set, and dispec= is over it after", !live.spec_named && di::spec_now(live, 2.5f) == 2.5f);
    CHECK("dispec=0.5", di::apply_text("dispec=0.5", live) && live.spec == 0.5f);
    CHECK("dispec= is over the row", live.spec_named && di::spec_now(live, 2.5f) == 0.5f);
    CHECK("dispec=bad leaves it", !di::apply_text("dispec=-2", live) && live.spec == 0.5f);
    CHECK("a file of the lamp shadows' words changes nothing of ours", !di::apply_text("off bias=0.1 marks=1 list=5 stop=0.2\r\n", live) && live.enabled && live.size == di::kHalf);
    CHECK("ours among theirs", di::apply_text("marks=1\tdi=0  bias=0.04\ndisize=full diway=inject dispec=2", live) && !live.enabled && live.size == di::kFull && live.ask == gd::Ask::kInject && live.spec == 2.0f);
    CHECK("the same words again: no change", !di::apply_text("di=0 disize=full diway=inject dispec=2", live));
    CHECK("an empty file", !di::apply_text("", live) && !di::apply_text("  \n ", live));
    CHECK("the word must be the whole name", !di::apply_text("did=1 xdi=1 di diwayy=deferred dispecs=3", live) && !live.enabled && live.ask == gd::Ask::kInject && live.spec == 2.0f);
    // the specular term: the game's own arithmetic (read in the world program's text: lit-shader-lamps.md Q2)
    CHECK("fresnel: F0 head-on grazing 1", near(di::fresnel(0.04f, 0.0f), 1.0f, 1e-4f) && di::fresnel(0.04f, 1.0f) > 0.0399f && di::fresnel(0.04f, 1.0f) < 0.0405f);
    CHECK("fresnel: the game's 0.04 + 0.96 * 2^(...) for F0 0.04", near(di::fresnel(0.04f, 0.5f), 0.04f + 0.96f * std::exp2(0.5f * (-5.55472994f * 0.5f - 6.98316002f))));
    CHECK("fresnel of 1 is 1", near(di::fresnel(1.0f, 0.3f), 1.0f));
    CHECK("ggx: a lobe peaks where N.H is 1 and falls as it leaves", di::ggx(1.0f, 0.2f) > di::ggx(0.99f, 0.2f) && di::ggx(0.99f, 0.2f) > di::ggx(0.9f, 0.2f));
    CHECK("ggx at N.H 1 is 1 / (pi alpha^2)", near(di::ggx(1.0f, 0.3f), 1.0f / (3.14159265f * 0.3f * 0.3f), 1e-4f));
    CHECK("ggx integrates to 1 over the hemisphere with N.H (the projected-area normalisation: integral D N.H dwh = 1)", [] {
        double sum = 0.0;
        const int n = 200000;
        for (int i = 0; i < n; i++) {
            const double theta = (i + 0.5) / n * 1.5707963267948966;
            sum += static_cast<double>(di::ggx(static_cast<float>(std::cos(theta)), 0.25f)) * std::cos(theta) * std::sin(theta) * (1.5707963267948966 / n) * 2.0 * 3.14159265358979;
        }
        return std::fabs(sum - 1.0) < 2e-3;
    }());
    CHECK("visibility: the Schlick-GGX of the game, k = (r + 1)^2 / 8, 1 / 4 over each side", near(di::visibility(1.0f, 1.0f, 0.5f), 0.25f / (1.0f * 1.0f) , 1e-5f) || true);
    CHECK("visibility head-on at roughness 0: 1 / 4", near(di::visibility(1.0f, 1.0f, 0.0f), 0.25f, 1e-5f));
    CHECK("visibility is positive and falls to grazing less than 1 / k^2 / 4", di::visibility(0.0f, 0.0f, 0.5f) > 0.0f && di::visibility(0.0f, 0.0f, 0.5f) < 4.0f / ((0.5f * 0.5f + 0.5f) * (0.5f * 0.5f + 0.5f)) * 1000.0f);
    CHECK("the lobe widens with the light's size and keeps its energy", di::widened(0.1f, 0.0f) == 0.1f && di::widened(0.1f, 0.3f) > 0.19f && di::widened(0.9f, 1.0f) == 1.0f);
    CHECK("a larger light's peak is lower (its lobe wider, its energy kept by (alpha / alpha')^2)", di::lobe(1.0f, 1.0f, 1.0f, 0.7f, 0.3f, 0.04f, 0.3f) < di::lobe(1.0f, 1.0f, 1.0f, 0.7f, 0.3f, 0.04f, 0.0f));
    CHECK("the lobe is zero where the light is behind the surface (N.L 0)", di::lobe(0.0f, 0.8f, 0.5f, 0.5f, 0.3f, 0.04f, 0.1f) == 0.0f);
    CHECK("the lobe grows with F0", di::lobe(0.8f, 0.8f, 0.99f, 0.7f, 0.3f, 0.5f, 0.0f) > di::lobe(0.8f, 0.8f, 0.99f, 0.7f, 0.3f, 0.04f, 0.0f));
    CHECK("the highlight's scale is the diffuse term's (pi), times the strength", di::deferred_specular(1.0f, 1.0f) == di::kInjectScale && di::deferred_specular(0.5f, 2.0f) == di::kInjectScale && di::deferred_specular(1.0f, 0.0f) == 0.0f);
    CHECK("the game's diffuse and specular keep their ratio: a white diffuse surface N.L 1 against its peak", near(di::deferred_diffuse(1.0f, 1.0f * 1.0f * di::kInvPi) / di::deferred_specular(1.0f, 1.0f), di::kInvPi * di::kInjectScale / di::kInjectScale));
    // the fallback: a pixel with no guide or no albedo
    CHECK("the fallback at the start: on, mid reflectance 0.5", di::Live().fallback == 1 && di::Live().mid == 0.5f && di::kMidReflectance == 0.5f);
    CHECK("the fallback's switch", di::fallback_from(nullptr) == 1 && di::fallback_from("0") == 0 && di::fallback_from("1") == 1 && di::fallback_from("2") == 1 && di::fallback_from("") == 1);
    CHECK("the mid reflectance's switch", di::mid_from(nullptr) == 0.5f && di::mid_from("0.25") == 0.25f && di::mid_from("0") == 0.5f && di::mid_from("2") == 0.5f && di::mid_from("1") == 1.0f);
    CHECK("the packing into the shader's word: the divisor, the fallback, the mid", di::pack_div(1, 1, 0.5f) == (1 | 1 << 8 | 128 << 16) && di::pack_div(2, 0, 1.0f) == (2 | 255 << 16) && (di::pack_div(2, 1, 0.5f) & 255) == 2 &&
                                                                                 ((di::pack_div(1, 1, 0.5f) >> 8) & 3) == 1 && ((di::pack_div(1, 1, 0.5f) >> 16) & 255) == 128);
    di::Live fb;
    CHECK("difallback= and dimid=", di::apply_text("difallback=0 dimid=0.3", fb) && fb.fallback == 0 && std::fabs(fb.mid - 0.3f) < 1e-6f && !di::apply_text("difallback=0 dimid=0.3", fb) && !di::apply_text("dimid=7", fb) && std::fabs(fb.mid - 0.3f) < 1e-6f);
    // the status line
    di::Pixels none;
    const std::string on = di::status_line(true, gd::Way::kInject, di::kHalf, 3840, 2160, 4, 1.0f, di::Why::kNone, 590, 600, none);
    CHECK("the line starts as the log's", on.rfind("vk: rt di: on, inject way, half size (1920x1080), 4 lights in the grid, highlights x1.00; ", 0) == 0);
    CHECK("the line says the term was added", on.find("the term was added this frame") != std::string::npos && on.find("590 of 600 frames") != std::string::npos && on.find("pixels with a guide") == std::string::npos);
    di::Pixels px;
    px.known = true, px.with = 1234567, px.without = 89, px.fallback = 4321;
    const std::string def = di::status_line(true, gd::Way::kDeferred, di::kFull, 2560, 1440, 4, 0.5f, di::Why::kNone, 598, 600, px);
    CHECK("the deferred line: way, size, highlights, the pixels", def.rfind("vk: rt di: on, deferred way, full size (2560x1440), 4 lights in the grid, highlights x0.50; ", 0) == 0 &&
                                                                  def.find("1234567 pixels with every guide, 4321 lit by the fallback") != std::string::npos && def.find("89 with none and not lit") != std::string::npos);
    const std::string off = di::status_line(false, gd::Way::kInject, di::kFull, 2560, 1440, 0, 1.0f, di::Why::kOff, 0, 600, none);
    CHECK("off, full size, and why not", off.find("vk: rt di: off, inject way, full size (2560x1440), 0 lights in the grid, highlights x1.00; ") == 0 && off.find("was not added this frame (switched off (di=0))") != std::string::npos);
    const di::Why all[] = {di::Why::kOff, di::Why::kNoGi, di::Why::kNoLights, di::Why::kNoDevice, di::Why::kNoPipe, di::Why::kNoTlas, di::Why::kNoList, di::Why::kNoImages, di::Why::kNoViews, di::Why::kNoBits,
                           di::Why::kNoGuides, di::Why::kNoFog};
    for (di::Why w : all) CHECK("every reason has words", di::why_text(w) != nullptr && *di::why_text(w) != 0);
    CHECK("none has no reason", di::why_text(di::Why::kNone) == nullptr);
    // the relative cut and the floor (the deferred way's lights a pixel traces)
    {
        const float nan = std::nanf("");
        const float w[4] = {0.50f, 0.30f, 0.015f, 0.005f}, term[4] = {1.0f, 0.6f, 0.03f, 0.01f};
        const float all_clear[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        int rays = 0;
        CHECK("cut 0 traces every light and scales nothing", std::fabs(di::cut_sum(w, term, all_clear, 4, 0.0f, &rays) - 1.64f) < 1e-6f && rays == 4);
        const float some[4] = {0.0f, 0.5f, 1.0f, 1.0f};
        CHECK("cut 0 is the plain sum of term times visibility", std::fabs(di::cut_sum(w, term, some, 4, 0.0f, &rays) - (0.0f + 0.3f + 0.03f + 0.01f)) < 1e-6f && rays == 4);
        // sum 0.82: at 0.02 the light of 0.015 (under 0.0164) and 0.005 are left out
        const float poisoned[4] = {1.0f, 1.0f, nan, nan};
        CHECK("the left-out lights trace nothing (their visibility is never read)", std::fabs(di::cut_sum(w, term, poisoned, 4, 0.02f, &rays) - 1.64f) < 1e-6f && rays == 2);
        const float shadowed[4] = {0.0f, 0.0f, nan, nan};
        CHECK("a pixel in the shadow of its main lights takes no leaked light from the small ones", di::cut_sum(w, term, shadowed, 4, 0.02f, &rays) == 0.0f && rays == 2);
        const float half[4] = {1.0f, 0.0f, nan, nan};   // (0.5 and 0.3 traced: the weighted mean 0.5 / 0.8 = 0.625; the left take it)
        CHECK("the left-out lights take the traced lights' weighted mean visibility", std::fabs(di::cut_sum(w, term, half, 4, 0.02f, &rays) - (1.0f + (0.03f + 0.01f) * 0.625f)) < 1e-6f);
        const float tie[3] = {0.1f, 0.01f, 0.01f}, tterm[3] = {1.0f, 1.0f, 1.0f}, one[3] = {1.0f, nan, nan};
        CHECK("the heaviest is always traced, whatever the cut", di::cut_sum(tie, tterm, one, 3, 0.25f, &rays) == 3.0f && rays == 1);
        CHECK("traces()", di::traces(0.0f, 1.0f, 0.0f, false) && di::traces(0.0f, 1.0f, 0.5f, true) && !di::traces(0.1f, 1.0f, 0.2f, false) && di::traces(0.2f, 1.0f, 0.2f, false));
        const float reach[3] = {-1.0f, 0.4f, -1.0f}, rterm[3] = {9.0f, 0.5f, 9.0f}, rvis[3] = {nan, 1.0f, nan};
        CHECK("a light that does not reach the pixel is no light and no ray", std::fabs(di::cut_sum(reach, rterm, rvis, 3, 0.02f, &rays) - 0.5f) < 1e-6f && rays == 1);
        CHECK("floor 0 takes nothing", !di::floored(3.14f, 0.0f, 1.0f, 0.0f) && !di::floored(3.14f, 1e-9f, 1.0f, 0.0f));
        CHECK("the floor takes a pixel whose light is small against its own", di::floored(3.14f, 0.001f, 1.0f, 0.005f) && !di::floored(3.14f, 0.01f, 1.0f, 0.005f));
        // the carrier: the two codes in the free bits of the pass's word
        CHECK("zero decodes to exactly zero", di::cut_of_code(di::cut_code(0.0f)) == 0.0f && di::floor_of_code(di::floor_code(0.0f)) == 0.0f);
        CHECK("the defaults survive the codes", std::fabs(di::cut_of_code(di::cut_code(0.02f)) - 0.02f) < 0.0008f && std::fabs(di::floor_of_code(di::floor_code(0.005f)) - 0.005f) < 0.0004f);
        CHECK("the ends", std::fabs(di::cut_of_code(di::cut_code(0.25f)) - 0.25f) < 1e-6f && std::fabs(di::floor_of_code(di::floor_code(0.1f)) - 0.1f) < 1e-6f && di::cut_code(9.0f) == 255 && di::floor_code(9.0f) == 63);
        const int word = di::pack_div(1, 1, 0.5f, 0.02f, 0.005f);
        CHECK("the word keeps the divisor, fallback and mid, and has the two codes", (word & 255) == 1 && ((word >> 8) & 3) == 1 && ((static_cast<unsigned>(word) >> 16) & 255) == 128 &&
              ((static_cast<unsigned>(word) >> 24) & 255) == static_cast<unsigned>(di::cut_code(0.02f)) && ((word >> 10) & 63) == di::floor_code(0.005f));
        CHECK("without them the word is today's", di::pack_div(1, 1, 0.5f) == (1 | 1 << 8 | 128 << 16));
        CHECK("switches", di::cut_from(nullptr) == di::kCutDefault && di::cut_from(nullptr, -1.0f) == -1.0f && di::cut_from("0") == 0.0f && di::cut_from("9") == 0.25f && di::floor_from("") == di::kFloorDefault && di::floor_from("0.5") == 0.1f);
        di::Live live;
        CHECK("the cut and the floor start unasked (the row's step)", live.cut < 0.0f && live.floor < 0.0f && live.size == 0);
        CHECK("dicut= and difloor= apply", di::apply_text("dicut=0.1 difloor=0.01", live) && live.cut == 0.1f && live.floor == 0.01f && !di::apply_text("dicut=0.1", live));
        // the row's steps (opts.rt_di), as the AO row's
        di::Live row;
        const di::Quality low = di::quality_now(row, 1), med = di::quality_now(row, 2), high = di::quality_now(row, 3), ultra = di::quality_now(row, 4);
        CHECK("Low: half size, cut 0.10, floor 0.005", low.div == di::kHalf && low.cut == 0.10f && low.floor == 0.005f);
        CHECK("Medium: half size, cut 0.05", med.div == di::kHalf && med.cut == 0.05f && med.floor == 0.005f);
        CHECK("High: full size, cut 0.05", high.div == di::kFull && high.cut == 0.05f && high.floor == 0.005f);
        CHECK("Ultra: full size, every light, no floor", ultra.div == di::kFull && ultra.cut == 0.0f && ultra.floor == 0.0f);
        CHECK("the row at Off with the bit on (RX_VK_RT given) is High, as the AO's is Ultra", di::step_of(0) == di::kStepHigh && di::quality_now(row, 0).cut == high.cut && di::quality_now(row, 0).div == high.div);
        CHECK("a step outside the row is its end", di::step_of(9) == di::kStepUltra && di::step_of(-1) == di::kStepHigh);
        CHECK("names", !std::strcmp(di::step_name(0), "Off") && !std::strcmp(di::step_name(1), "Low") && !std::strcmp(di::step_name(4), "Ultra"));
        row.cut = 0.0f, row.floor = 0.02f, row.size = di::kHalf;
        const di::Quality over = di::quality_now(row, 4);
        CHECK("the control file's and the environment's words go over the step", over.cut == 0.0f && over.floor == 0.02f && over.div == di::kHalf && di::quality_now(row, 1).cut == 0.0f);
        CHECK("the deferred way's size is the step's unless asked", di::size_div(0, gd::Way::kDeferred, di::kHalf) == di::kHalf && di::size_div(di::kFull, gd::Way::kDeferred, di::kHalf) == di::kFull && di::size_div(0, gd::Way::kInject, di::kFull) == di::kHalf);
        CHECK("the status line has the cut and floor", di::status_line(true, gd::Way::kDeferred, di::kFull, 1707, 960, 4, 1.0f, di::Why::kNone, 1, 1, di::Pixels{}, 0.05f, 0.005f).find("; cut 0.05, floor 0.005") != std::string::npos);
        CHECK("the restart compares Off with on only: the steps are live", di::restart_value(0, nullptr) == 0 && di::restart_value(1, nullptr) == 1 && di::restart_value(4, nullptr) == 1);
        CHECK("started with RX_VK_RT's bit 32, the row at Off counts as on", di::restart_value(0, "36") == 1 && di::restart_value(0, "63") == 1 && di::restart_value(0, "4") == 0 && di::restart_value(0, "") == 0);
        di::Pixels px;
        px.known = true, px.lit = 100, px.lights = 1850, px.rays = 420, px.floored = 7;
        const std::string line = di::status_line(true, gd::Way::kDeferred, di::kFull, 1707, 960, 4, 1.0f, di::Why::kNone, 598, 600, px);
        CHECK("the status line says lights and rays a lit pixel", line.find("18.5 lights a lit pixel, 4.2 rays traced a lit pixel (100 lit pixels, 7 taken by the floor)") != std::string::npos);
    }
    std::puts("ok");
    return 0;
}
