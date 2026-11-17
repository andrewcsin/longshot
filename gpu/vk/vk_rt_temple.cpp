// The path-traced mode inside a building: see vk_rt_temple.h and rt_temple_policy.h.
#include "vk_rt_temple.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include "vk_rt.h"
#include "vk_rt_glass.h"

namespace mkwvk::rt::temple {
namespace {

struct State {
    std::mutex mu;
    rt_temple::Live live;   // (both rules off: shell=1 and roofkeep=1 turn them on)
    rt_temple::Room room;
    std::string last_ctl;
    float eye[3]{};
    uint64_t last_mark = 0, frames = 0, inside_frames = 0, roof_frames = 0, boxes = 0, marks = 0, flips = 0;
    bool started = false;
};
State& st() {
    static State& s = *new State;
    return s;
}
std::atomic<bool> g_shell{true}, g_inside{false};

void start(State& S) {
    if (S.started) return;
    S.started = true;
    if (const char* e = getenv("RX_VK_RT_SHELL")) S.live.shell = std::atoi(e) != 0;
    if (const char* e = getenv("RX_VK_RT_ROOFKEEP")) S.live.roofkeep = std::atoi(e) != 0;
    g_shell = S.live.shell;
}

}  // namespace

bool keptclass() {
    State& S = st();
    std::lock_guard lk(S.mu);
    start(S);
    return S.live.shell;
}

void note_model(uint64_t key, const big::Geom& g, const float m[12]) {
    State& S = st();
    float lo[3], hi[3];
    {
        std::lock_guard lk(S.mu);
        start(S);   // (the boxes are read whatever the words say: the estimate and the status line are for reading; the geometry's own boxes are cached)
    }
    if (!big::world_box(key, g, m, lo, hi)) return;
    std::lock_guard lk(S.mu);
    S.room.add({{lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}}, S.eye);
    S.boxes++;
}

bool frame(const float eye[3], bool eye_valid, bool path_mode, uint64_t presents) {
    State& S = st();
    std::lock_guard lk(S.mu);
    start(S);
    if (presents % 30 == 0) {
        static const char* const path = getenv("RX_VK_RT_PT_CTL");
        char text[1024]{};
        if (path && *path) {
            if (FILE* f = fopen(path, "rb")) {
                const size_t n = fread(text, 1, sizeof text - 1, f);
                fclose(f);
                const std::string now(text, n);
                if (now != S.last_ctl) {
                    S.last_ctl = now;
                    if (rt_temple::apply_text(now, S.live)) {
                        g_shell = S.live.shell;
                        glass::rules_changed();   // (the kept class changes the masks of the stored rows: they are written again, as the glass rule's change does)
                        logf("vk: rt temple: shell=%d roofkeep=%d (shadow-only casters %s the rays inside a building; the models seen inside %s kept)", S.live.shell ? 1 : 0, S.live.roofkeep ? 1 : 0,
                             S.live.shell ? "leave" : "stay in", S.live.roofkeep ? "are" : "are not");
                    }
                }
            }
        }
    }
    if (eye_valid) std::copy(eye, eye + 3, S.eye);
    const bool was = S.room.inside;
    const bool inside = path_mode && S.room.frame();
    if (!path_mode) S.room = rt_temple::Room{};
    g_inside = inside;
    S.frames++;
    if (inside) S.inside_frames++, S.roof_frames += S.room.roof_known ? 1u : 0u;
    if (inside != was) {
        S.flips++;
        logf("vk: rt temple: the camera is %s a building (a model of its own %.0f m or more across has the eye inside it with a roof's room above; roof %s among the models it has)", inside ? "inside" : "no longer inside",
             static_cast<double>(rt_temple::kRoomDiagonal), S.room.roof_known ? "known" : "not known");
    }
    bool mark = false;
    if (rt_temple::mark_due(S.live, inside, presents, S.last_mark)) S.last_mark = presents, S.marks++, mark = true;
    if (S.frames % 600 == 0 && (S.boxes || S.inside_frames))
        logf("vk: rt temple: shell=%d roofkeep=%d; in the last 600 frames the camera was inside %llu (a roof known in %llu), %llu model boxes read, %llu changes of inside/outside, %llu preload marks; the rays' mask is %#x%s",
             S.live.shell ? 1 : 0, S.live.roofkeep ? 1 : 0, static_cast<unsigned long long>(S.inside_frames), static_cast<unsigned long long>(S.roof_frames), static_cast<unsigned long long>(S.boxes),
             static_cast<unsigned long long>(S.flips), static_cast<unsigned long long>(S.marks), inside && S.live.shell ? 0x17u : 0x9fu, inside && S.live.shell ? " (shadow-only casters left out)" : ""),
        S.inside_frames = S.roof_frames = S.boxes = S.flips = S.marks = 0;
    return mark;
}

uint32_t ray_mask(uint32_t chosen) {
    if (chosen != 0x9fu) return chosen;
    return rt_temple::ray_mask(0x9f, g_shell.load(std::memory_order_relaxed), g_inside.load(std::memory_order_relaxed));
}

uint32_t light_ray_mask() { return g_shell.load(std::memory_order_relaxed) ? 0x17u : 0x9fu; }

}  // namespace mkwvk::rt::temple
