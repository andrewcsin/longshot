// RX_VK_RT_COST (vk_rt_cost.h)
#include "vk_rt_cost.h"

#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace mkwvk::rt::cost {

int mode_read() {
    const char* e = getenv("RX_VK_RT_COST");
    if (!e || !*e) return 2;   // (sampled: one frame in 8)
    return atoi(e) == 0 ? 0 : 1;
}

void frame_next(uint64_t presents) {
    static const int m = mode_read();
    frame_flag().store(m == 1 || (m == 2 && (presents + 1) % 8 == 0), std::memory_order_relaxed);
}

namespace {
struct Hooks {
    std::atomic<int64_t> ns[kHookCount];
    std::atomic<uint64_t> calls[kHookCount];
};
Hooks& hooks() {
    static Hooks& h = *new Hooks;
    return h;
}
const char* const kHookNames[kHookCount] = {"the game's lamp list (lights_note_draw)", "the emission census (emit::draw)", "the emitter lights' look at a draw (emitters::draw)",
                                            "scene_note_draw (the notes, the materials; the two above are inside it)", "mask_note_draw", "gi_note_draw", "mask_before_draw (the traced AO)",
                                            "guides_before_draw", "gi_before_draw", "refl_before_draw", "lamps_before_draw", "the sets bound to a lit draw (gi, reflections, lamps, guides)",
                                            "scene_after_draw, mask_after_draw, gi_after_draw", "scene_xfb_wanted", "mask, gi, refl after a dispatch", "scene_present, mask_present, gi_present", "xfb_cloth_note (the swaying cloth, inside scene_note_draw)", "  of refl_before_draw: waiting for its lock", "  of refl_before_draw: the buffer way's after_draw", "  of that: under the buffer way's lock", "  of refl_before_draw: the lock-free path after the capture", "emitters::draw's vertex stage run on the CPU (inside it)", "emitters::draw's island search (inside it)", "the emissive list and cell lists rebuilt (Book::update, inside it)", "the opening evidence's asking (inside emitters::draw)", "the measured results taken in (measure_result)", "the offscreen look (draw_offscreen, inside scene_note_draw)", "material_note (a lit draw's material, tint, emission and window records, inside scene_note_draw)", "cloth::flagged (asked of each draw, inside scene_note_draw)"};
}   // namespace

void add(Hook h, int64_t ns) {
    hooks().ns[h].fetch_add(ns, std::memory_order_relaxed);
    hooks().calls[h].fetch_add(1, std::memory_order_relaxed);
}

void report(Acc& a) {
    if (!a.frames) return;
    const double f = (double)a.frames, ms = 1e-6 / f;
    logf("vk: rt scene cost (a frame, over %llu): top level %.3f ms = loop over the notes and statics %.3f (near test %.3f in %.1f calls, %.1f of them for kept instances), the remembered walk %.3f, "
         "of both place %.3f (its hooks %.3f; %.1f placed), upload and flushes %.3f (%.0f KB); looked at: %.1f notes, %.1f statics, %.1f remembered",
         (unsigned long long)a.frames, a.total * ms, a.main * ms, a.search * ms, a.near_calls / f, a.near_kept / f, a.remembered * ms, a.place * ms, a.hooks * ms, a.placed / f, a.flush * ms,
         a.flush_bytes / f / 1024.0, a.own / f, a.statics / f, a.remembered_n / f);
    static const char* const names[4] = {"casters 0x80", "blockers 0x40", "cutouts", "others"};
    for (int c = 0; c < 4; c++)
        logf("vk: rt scene cost: kept %s a frame by distance from the camera: <25 m %.1f, <50 %.1f, <100 %.1f, <200 %.1f, <400 %.1f, farther %.1f", names[c], a.dist[c][0] / f, a.dist[c][1] / f,
             a.dist[c][2] / f, a.dist[c][3] / f, a.dist[c][4] / f, a.dist[c][5] / f);
    logf("vk: rt scene cost: kept instances a frame by frames since the camera drew them: static shadow map's %.1f, up to 60 %.1f, up to 600 %.1f, up to 3600 %.1f, older %.1f", a.age[0] / f,
         a.age[1] / f, a.age[2] / f, a.age[3] / f, a.age[4] / f);
    {   // (one line, sorted: every part of ours on the replay thread, the mean ms of a timed frame. The top level's parts are inside "top level", scene_note_draw's inside its own and the cloth's note inside that)
        struct Part { const char* name; double ms; };
        std::vector<Part> parts = {{"top level (scene_tlas) in all", a.total * ms}, {"  of it the notes' and statics' loop", a.main * ms}, {"  of it the remembered walk", a.remembered * ms}, {"  of it the instances' upload and flushes", a.flush * ms},
                                   {"  of it the unseen swaying draws placed from their capture", a.cloth_keep * ms}};
        for (int i = 0; i < kHookCount; i++) parts.push_back({kHookNames[i], static_cast<double>(hooks().ns[i].load()) * ms});
        std::sort(parts.begin(), parts.end(), [](const Part& x, const Part& y) { return x.ms > y.ms; });
        std::string line;
        char one[220];
        for (size_t i = 0; i < parts.size() && i < 12 && parts[i].ms > 0.0005; i++) {
            std::snprintf(one, sizeof one, "%s%s %.3f", line.empty() ? "" : "; ", parts[i].name, parts[i].ms);
            line += one;
        }
        logf("vk: rt cpu by part (ms a frame, the mean of %llu timed frames of 8, largest first): %s", static_cast<unsigned long long>(a.frames), line.c_str());
    }
    // (the hooks of the replay's draws, apart from the top level: what ray tracing adds to the replay thread's `draw` and frame end, a frame's mean, largest first)
    int order[kHookCount];
    double total = 0;
    int64_t ns[kHookCount];
    for (int i = 0; i < kHookCount; i++) order[i] = i, ns[i] = hooks().ns[i].exchange(0), total += (double)ns[i] * ms;
    std::sort(order, order + kHookCount, [&](int x, int y) { return ns[x] > ns[y]; });
    logf("vk: rt scene cost: the ray tracing hooks outside the top level, %.3f ms a frame in all (scene_note_draw's two lines above it are inside it):", total);
    for (int i = 0; i < kHookCount; i++) {
        const uint64_t calls = hooks().calls[order[i]].exchange(0);
        if (!calls) continue;
        logf("vk: rt scene cost:   %-72s %.3f ms a frame, %.1f calls, %.2f us a call", kHookNames[order[i]], ns[order[i]] * ms, calls / f, (double)ns[order[i]] * 1e-3 / (double)calls);
    }
    a = Acc{};
}

}   // namespace mkwvk::rt::cost
