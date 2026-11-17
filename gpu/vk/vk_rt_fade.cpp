// The cut-outs' alpha reference: see vk_rt_fade.h and rt_fade_policy.h.
#include "vk_rt_fade.h"

#include <atomic>

#include "vk_rt.h"
#include "vk_rt_alphax.h"

namespace mkwvk::rt::fade {
namespace {

std::atomic<uint64_t> g_bucket[6], g_notes{0}, g_ticks{0};
std::atomic<float> g_lo{1e30f}, g_hi{-1e30f};
const char* const kNames[6] = {"at or under 0 (whole)", "in (0, 0.5)", "0.5", "in (0.5, 1]", "over 1 (left out)", "not a number (whole)"};

}  // namespace

rt_fade::Rule note(float word) {
    g_bucket[rt_fade::bucket_of(word)]++, g_notes++;
    if (std::isfinite(word)) {
        float lo = g_lo.load(), hi = g_hi.load();
        while (word < lo && !g_lo.compare_exchange_weak(lo, word)) {}
        while (word > hi && !g_hi.compare_exchange_weak(hi, word)) {}
    }
    return rt_fade::rule_of(word, alphax::fade_rule());
}

void tick() {
    if (g_ticks++ % 600 != 599 || !g_notes.load()) return;
    char line[600];
    int n = snprintf(line, sizeof line, "vk: rt alpha fade: the cut-outs' alpha reference (c5[108]) in the last 600 frames, %llu notes (%s): ", static_cast<unsigned long long>(g_notes.load()),
                     alphax::fade_rule() ? "read as the game reads it: over 1 left out, at or under 0 whole" : "the old rule: only (0, 1], any other 0.5");
    bool first = true;
    for (int i = 0; i < 6; i++) {
        const uint64_t v = g_bucket[i].exchange(0);
        if (!v) continue;
        n += snprintf(line + n, sizeof line - n, "%s%llu %s", first ? "" : ", ", static_cast<unsigned long long>(v), kNames[i]);
        first = false;
    }
    snprintf(line + n, sizeof line - n, "; the lowest %.3f, the highest %.3f", static_cast<double>(g_lo.exchange(1e30f)), static_cast<double>(g_hi.exchange(-1e30f)));
    logf("%s", line);
    g_notes = 0;
}

}  // namespace mkwvk::rt::fade
