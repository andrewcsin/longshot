// The cut-outs' alpha reference (gpu/vk/rt_fade_policy.h): a word at or under 0 keeps every alpha, a word past 1 keeps none, a word in (0, 1] is taken to 1/64 and never to 0, a NaN keeps every alpha, and the old
// rule (the live word fade=0) is as it was. tests/test_rt_fade.py builds and runs this. No Vulkan.
#include "../gpu/vk/rt_fade_policy.h"

#include <cmath>
#include <cstdio>
#include <limits>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

int main() {
    using namespace mkwvk::rt_fade;
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    // the new rule (fade=1)
    CHECK("0.5 is 0.5", rule_of(0.5f, true).known && rule_of(0.5f, true).used == 0.5f && !rule_of(0.5f, true).hidden);
    CHECK("1 is 1, still drawn", rule_of(1.0f, true).used == 1.0f && !rule_of(1.0f, true).hidden);
    CHECK("just past 1 is hidden", rule_of(1.0001f, true).hidden && rule_of(1.0001f, true).used == kHidden);
    CHECK("a large word and infinity are hidden", rule_of(40.0f, true).hidden && rule_of(inf, true).hidden);
    CHECK("0 passes every alpha: whole, not hidden", rule_of(0.0f, true).known && rule_of(0.0f, true).used == 0.0f && !rule_of(0.0f, true).hidden);
    CHECK("a negative word and -inf pass every alpha", rule_of(-3.0f, true).used == 0.0f && rule_of(-inf, true).used == 0.0f && !rule_of(-inf, true).hidden);
    CHECK("a NaN word discards nothing: whole", rule_of(nan, true).known && rule_of(nan, true).used == 0.0f && !rule_of(nan, true).hidden);
    CHECK("a word in (0, 1] is quantized to 1/64", std::fabs(rule_of(0.503f, true).used - 0.5f) < 1e-6f && std::fabs(rule_of(0.52f, true).used - 33.0f / 64.0f) < 1e-6f);
    CHECK("a tiny positive word is not 0 (0 would be the pass-all)", rule_of(0.0001f, true).used == kStep);
    CHECK("a fade through (0.5, 1] passes through at most 33 sets", [] {
        float last = -1;
        int sets = 0;
        for (int i = 0; i <= 5000; i++) {
            const float used = rule_of(0.5f + 0.5f * static_cast<float>(i) / 5000.0f, true).used;
            if (used != last) sets++;
            last = used;
        }
        return sets <= 33;
    }());
    CHECK("the quantized reference never decreases as the word rises", [] {
        float last = 0;
        for (int i = 1; i <= 2000; i++) {
            const float used = rule_of(static_cast<float>(i) / 2000.0f, true).used;
            if (used < last) return false;
            last = used;
        }
        return true;
    }());
    // the old rule (fade=0)
    CHECK("old: (0, 1] as it is", rule_of(0.503f, false).known && rule_of(0.503f, false).used == 0.503f && rule_of(1.0f, false).used == 1.0f);
    CHECK("old: any other word is unknown, the default 0.5", !rule_of(1.5f, false).known && !rule_of(0.0f, false).known && !rule_of(-1.0f, false).known && !rule_of(nan, false).known &&
                                                            rule_of(1.5f, false).used == 0.5f && !rule_of(1.5f, false).hidden);
    // the status line's ranges
    CHECK("buckets", bucket_of(0.0f) == 0 && bucket_of(-2.0f) == 0 && bucket_of(0.25f) == 1 && bucket_of(0.5f) == 2 && bucket_of(0.75f) == 3 && bucket_of(1.0f) == 3 && bucket_of(1.5f) == 4 &&
                         bucket_of(inf) == 4 && bucket_of(nan) == 5);
    std::printf("ok\n");
    return 0;
}
