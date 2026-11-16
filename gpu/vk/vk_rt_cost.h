// Where the ray tracing scene's CPU time goes (docs/ray-tracing.md, Cost counters): RX_VK_RT_COST=1 times the loops of
// scene_tlas (vk_rt_scene.cpp) and counts what its hooks write, and says the shares in one line every 600 frames, with the kept
// instances by distance from the camera, class and age. Off by default: with it off every hook is one load. Ours, not #727's.
#pragma once

#include <cstdint>

#include "vk_internal.h"

namespace mkwvk::rt::cost {

/// RX_VK_RT_COST=1, read once
bool on();

/// What a status period adds up (nanoseconds from prof_now(), counts, bytes)
struct Acc {
    int64_t main = 0;        // (the loop over the frame's notes, carried and the static shadow map's casters; the near test's and place's time are inside it)
    int64_t remembered = 0;  // (the walk of the models the camera drew, kept)
    int64_t search = 0;      // (near_first, summed over its calls)
    int64_t place = 0;       // (the place lambda, hooks included)
    int64_t hooks = 0;       // (of it: hit::place, hit::tally, hrec::place)
    int64_t flush = 0;       // (the instances' upload and hit::flush, hrec::flush)
    int64_t total = 0;       // (scene_tlas)
    uint64_t near_calls = 0, near_kept = 0, placed = 0, flush_bytes = 0, frames = 0;
    uint64_t own = 0, statics = 0, remembered_n = 0;   // (entries looked at in a frame: notes and carried, statics, the remembered map)
    uint64_t dist[4][6]{};   // (kept instances placed, by class (caster, blocker, cutout, other) and distance from the eye: 25, 50, 100, 200, 400 m, over)
    uint64_t age[5]{};       // (by frames since the camera drew it: a static of the shadow map, 60, 600, 3600, more)
};

/// Adds the time between construction and destruction to a field
struct Span {
    int64_t& into;
    int64_t t0;
    bool live;
    Span(int64_t& to, bool enabled) : into(to), t0(enabled ? prof_now() : 0), live(enabled) {}
    ~Span() {
        if (live) into += prof_now() - t0;
    }
};

/// A kept instance placed: its class from the mask, its place against the eye, its age (-1: a static of the shadow map)
inline void kept(Acc& a, uint8_t mask, const float* m, const float* eye, int64_t age) {
    const int c = mask & 0x80 ? 0 : mask & 0x40 ? 1 : mask & 0x02 ? 2 : 3;
    float d = 0;
    for (int i = 0; i < 3; i++) d += (m[i * 4 + 3] - eye[i]) * (m[i * 4 + 3] - eye[i]);
    static const float edges[5] = {25.0f * 25.0f, 50.0f * 50.0f, 100.0f * 100.0f, 200.0f * 200.0f, 400.0f * 400.0f};
    int b = 0;
    while (b < 5 && d >= edges[b]) b++;
    a.dist[c][b]++;
    a.age[age < 0 ? 0 : age <= 60 ? 1 : age <= 600 ? 2 : age <= 3600 ? 3 : 4]++;
}

/// The period's line, and the counters cleared
void report(Acc& a);

}   // namespace mkwvk::rt::cost
