// The lantern lights in the picture's rules (gpu/vk/rt_di_policy.h), run on invented values. tests/test_rt_di.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_di_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace di = mkwvk::rt_di;
namespace show = mkwvk::rt_show;

int main() {
    // the bit's gating: 32 needs 4 (the GI term is what the lit programs read), and nothing else changes
    CHECK("the bits", di::kBit == 32 && di::kGiBit == 4);
    CHECK("32 with 4 stands", di::gate(32 | 4) == (32 | 4) && di::gate(63) == 63 && di::gate(36) == 36);
    CHECK("32 without 4 is dropped, the other bits stay", di::gate(32) == 0 && di::gate(32 | 1 | 2 | 8 | 16) == (1 | 2 | 8 | 16));
    CHECK("no 32: as it was", di::gate(0) == 0 && di::gate(4) == 4 && di::gate(31) == 31 && di::gate(15) == 15);
    CHECK("refused: 32 without 4 only", di::refused(32) && di::refused(33) && !di::refused(36) && !di::refused(4) && !di::refused(0) && !di::refused(31));
    CHECK("a refused bit leaves no mode on when it was alone", di::gate(32) == 0);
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
    // the control file
    di::Live live;
    CHECK("on and half at the start", live.enabled && live.div == di::kHalf);
    CHECK("di=0 turns it off", di::apply_text("di=0\n", live) && !live.enabled);
    CHECK("di=1 turns it on", di::apply_text("di=1", live) && live.enabled);
    CHECK("disize=full", di::apply_text("disize=full", live) && live.div == di::kFull);
    CHECK("disize=half", di::apply_text("disize=half", live) && live.div == di::kHalf);
    CHECK("a file of the lamp shadows' words changes nothing of ours", !di::apply_text("off bias=0.1 marks=1 list=5 stop=0.2\r\n", live) && live.enabled && live.div == di::kHalf);
    CHECK("ours among theirs", di::apply_text("marks=1\tdi=0  bias=0.04\ndisize=full", live) && !live.enabled && live.div == di::kFull);
    CHECK("the same words again: no change", !di::apply_text("di=0 disize=full", live));
    CHECK("an empty file", !di::apply_text("", live) && !di::apply_text("  \n ", live));
    CHECK("the word must be the whole name", !di::apply_text("did=1 xdi=1 di", live) && !live.enabled);
    // the status line
    const std::string on = di::status_line(true, di::kHalf, 3840, 2160, 4, di::Why::kNone, 590, 600);
    CHECK("the line starts as the log's", on.rfind("vk: rt di: on, half size (1920x1080), 4 lights in the grid; ", 0) == 0);
    CHECK("the line says the term was added", on.find("the term was added this frame") != std::string::npos && on.find("590 of 600 frames") != std::string::npos);
    const std::string off = di::status_line(false, di::kFull, 2560, 1440, 0, di::Why::kOff, 0, 600);
    CHECK("off, full size, and why not", off.find("vk: rt di: off, full size (2560x1440), 0 lights in the grid; ") == 0 && off.find("was not added this frame (switched off (di=0))") != std::string::npos);
    const di::Why all[] = {di::Why::kOff, di::Why::kNoGi, di::Why::kNoLights, di::Why::kNoDevice, di::Why::kNoPipe, di::Why::kNoTlas, di::Why::kNoList, di::Why::kNoImages, di::Why::kNoViews, di::Why::kNoBits};
    for (di::Why w : all) CHECK("every reason has words", di::why_text(w) != nullptr && *di::why_text(w) != 0);
    CHECK("none has no reason", di::why_text(di::Why::kNone) == nullptr);
    std::puts("ok");
    return 0;
}
