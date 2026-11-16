// The Ray tracing: lantern light row's rules (gpu/vk/rt_emitter_gain.h), run on invented values. tests/test_rt_emitter_gain.py builds and runs this.
// No Vulkan, no game.
#include "../gpu/vk/rt_emitter_gain.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rt = mkwvk::rt;

int main() {
    // the steps: the middle is exactly 1, a step is a factor 1.25, the ends are about 0.02 and 50
    CHECK("the middle step is exactly 1", rt::gain_of(rt::kGainMid) == 1.0f);
    CHECK("one up is 1.25, one down 0.8", rt::gain_of(rt::kGainMid + 1) == 1.25f && std::fabs(rt::gain_of(rt::kGainMid - 1) - 0.8f) < 1e-6f);
    CHECK("two down is 0.64", std::fabs(rt::gain_of(rt::kGainMid - 2) - 0.64f) < 1e-6f);
    CHECK("the first step", rt::gain_of(0) > 0.015f && rt::gain_of(0) < 0.025f);
    CHECK("the last step", rt::gain_of(rt::kGainSteps) > 50.0f && rt::gain_of(rt::kGainSteps) < 60.0f);
    CHECK("the row is symmetric about the middle", rt::kGainSteps == 2 * rt::kGainMid);
    for (int s = 0; s < rt::kGainSteps; s++) CHECK("each step is 1.25 times the one below", std::fabs(rt::gain_of(s + 1) / rt::gain_of(s) - 1.25f) < 1e-4f);
    CHECK("a step outside the row is its nearest end", rt::gain_of(-5) == rt::gain_of(0) && rt::gain_of(1000) == rt::gain_of(rt::kGainSteps));
    CHECK("the default step is x0.0859, eleven under the middle", rt::kGainDefaultStep == rt::kGainMid - 11 && !std::strcmp(rt::gain_text(rt::kGainDefaultStep), "x0.0859"));
    // the start: the nearest step by ratio
    CHECK("1 is the middle", rt::step_of(1.0f) == rt::kGainMid);
    for (int s = 0; s <= rt::kGainSteps; s++) CHECK("every step's gain finds its step", rt::step_of(rt::gain_of(s)) == s);
    CHECK("2 is nearest the third step up, 1.95", rt::step_of(2.0f) == rt::kGainMid + 3 && std::fabs(rt::gain_of(rt::step_of(2.0f)) - 1.953f) < 1e-2f);
    CHECK("1.1 is nearer 1 than 1.25", rt::step_of(1.1f) == rt::kGainMid && rt::step_of(1.15f) == rt::kGainMid + 1);
    CHECK("beyond the ends: the end", rt::step_of(1e4f) == rt::kGainSteps && rt::step_of(1e-6f) == 0 && rt::step_of(0.0f) == 0);
    CHECK("not a number: 1", rt::step_of(std::nanf("")) == rt::kGainMid && rt::step_of(INFINITY) == rt::kGainMid);
    // the keys: one step, stopping at the ends
    CHECK("down and up", rt::gain_stepped(rt::kGainMid, -1) == rt::kGainMid - 1 && rt::gain_stepped(rt::kGainMid, 1) == rt::kGainMid + 1);
    CHECK("the ends stop", rt::gain_stepped(0, -1) == 0 && rt::gain_stepped(rt::kGainSteps, 1) == rt::kGainSteps);
    int step = rt::kGainMid;
    for (int i = 0; i < 100; i++) step = rt::gain_stepped(step, 1);
    CHECK("a hundred ups end at the top", step == rt::kGainSteps);
    // the text
    CHECK("the middle", !std::strcmp(rt::gain_text(rt::kGainMid), "x1"));
    CHECK("two down", !std::strcmp(rt::gain_text(rt::kGainMid - 2), "x0.64"));
    CHECK("one up", !std::strcmp(rt::gain_text(rt::kGainMid + 1), "x1.25"));
    CHECK("the first and last", !std::strcmp(rt::gain_text(0), "x0.018") && !std::strcmp(rt::gain_text(rt::kGainSteps), "x55.5"));
    // the log's change detector: the first call is told (the start's step)
    CHECK("the first call is told", rt::gain_changed(rt::kGainMid));
    CHECK("the same step is not", !rt::gain_changed(rt::kGainMid));
    CHECK("another is", rt::gain_changed(rt::kGainMid - 1));
    CHECK("and not again", !rt::gain_changed(rt::kGainMid - 1));
    std::puts("ok");
    return 0;
}
