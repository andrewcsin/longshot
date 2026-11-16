// RX_VK_RT_COST (vk_rt_cost.h)
#include "vk_rt_cost.h"

#include <cstdlib>

namespace mkwvk::rt::cost {

bool on() {
    static const bool v = [] {
        const char* e = getenv("RX_VK_RT_COST");
        return e && *e && atoi(e) != 0;
    }();
    return v;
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
    a = Acc{};
}

}   // namespace mkwvk::rt::cost
