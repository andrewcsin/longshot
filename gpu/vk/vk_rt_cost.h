// Where the ray tracing scene's CPU time goes (docs/ray-tracing.md, Cost counters): RX_VK_RT_COST=1 times the loops of
// scene_tlas (vk_rt_scene.cpp) and counts what its hooks write, and says the shares in one line every 600 frames, with the kept
// instances by distance from the camera, class and age. Off by default: with it off every hook is one load. Ours, not #727's.
#pragma once

#include <atomic>
#include <cstdint>

#include "vk_internal.h"

namespace mkwvk::rt::cost {

/// RX_VK_RT_COST: unset (the default) times one frame in 8 and says the means every 600 presents in one line, sorted (the sampled frames only: the flag changes at a present, so a frame is timed whole or not at all); 1 every frame; 0 none.
/// With a frame not timed every hook is one load
int mode_read();
inline bool enabled() {
    static const int m = mode_read();
    return m != 0;
}
inline std::atomic<bool>& frame_flag() {
    static std::atomic<bool> f{false};
    return f;
}
/// Whether this frame is timed
inline bool on() { return frame_flag().load(std::memory_order_relaxed); }
/// At a frame's end (scene_present): decides whether the next one is timed
void frame_next(uint64_t presents);

/// The time scene_tlas took inside a hook (the first call of the frame is made from mask_before_draw's): the hook's time is without it
inline int64_t& nested() {
    static thread_local int64_t v = 0;
    return v;
}

/// The ray tracing parts' hooks in the replay's draws and frames (vk_draw.cpp's draw(), scene_note_draw, vk_replay.cpp's present), each timed with the replay's clock while RX_VK_RT_COST=1:
/// what they cost the replay thread a frame apart from the top level
enum Hook : int {
    kLights,        // (lights_note_draw: the game's lamp list)
    kEmit,          // (emit::draw, the emission census)
    kEmitters,      // (emitters::draw: a lantern's bulb a light of ours)
    kSceneNote,     // (scene_note_draw: the draws' notes, the materials' lookups; of it the two above are apart)
    kMaskNote,      // (mask_note_draw)
    kGiNote,        // (gi_note_draw)
    kMaskBefore,    // (mask_before_draw: the traced AO into the SSAO image)
    kGuidesBefore,  // (guides_before_draw: the guide buffers' stores, the deferred lantern lights' pass)
    kGiBefore,      // (gi_before_draw)
    kReflBefore,    // (refl_before_draw)
    kLampsBefore,   // (lamps_before_draw)
    kBinds,         // (the four sets bound to a lit draw: gi, reflections, lamps, guides)
    kAfter,         // (scene_after_draw, mask_after_draw, gi_after_draw: after the draw)
    kXfb,           // (scene_xfb_wanted, asked of each draw)
    kDispatch,      // (mask, gi and reflections after a compute dispatch)
    kPresent,       // (scene_present, mask_present, gi_present: a frame's end)
    kCloth,         // (xfb_cloth_note: the swaying cloth's capture asked of a draw; inside scene_note_draw's time)
    kReflLock,      // (ours: refl_before_draw's wait for its lock, in the draws that still take it: of kReflBefore)
    kReflBufAfter,  // (ours: the buffer way's after_draw whole: of kReflBefore)
    kReflBufLocked, // (ours: the buffer way's after_draw under its lock: the draws that store a request, and a frame's first; of kReflBufAfter)
    kReflFast,      // (ours: refl_before_draw's lock-free path, the draws after the capture: of kReflBefore)
    kEmVertex,      // (inside emitters::draw: the vertex stage run on the CPU for a draw's world triangles, emit::triangles_of)
    kEmIslands,     // (inside emitters::draw: the search for a draw's flat islands, island_shapes)
    kEmList,        // (inside emitters::draw's frame: the emissive list's and its cell lists' rebuild, Book::update)
    kEmAsk,         // (inside emitters::draw: the opening evidence's asking: the lookup of a draw, the table of those left alone)
    kEmMeasure,     // (the measurement's results taken into the emitters' bookkeeping, measure_result)
    kEmOffscreen,   // (the emitters' look at the draws into other targets: the particle layers, the shadow maps; scene_note_draw's, not emitters::draw's: with emitauto every blended one is looked at, bounded by 3 ms a frame)
    kMaterial,      // (material_note: a lit draw's material, its tint, emission and window records, the emitters' slot note; inside scene_note_draw's time)
    kClothFlag,     // (cloth::flagged, asked of each draw; inside scene_note_draw's time)
    kHookCount
};
void add(Hook h, int64_t ns);
/// Runs f; with the switch on, times it into the hook
template <class F>
inline void timed(Hook h, F&& f) {
    if (!on()) return void(f());
    const int64_t t0 = prof_now(), n0 = nested();
    f();
    add(h, prof_now() - t0 - (nested() - n0));
}

/// What a status period adds up (nanoseconds from prof_now(), counts, bytes)
struct Acc {
    int64_t main = 0;        // (the loop over the frame's notes, carried and the static shadow map's casters; the near test's and place's time are inside it)
    int64_t remembered = 0;  // (the walk of the models the camera drew, kept)
    int64_t search = 0;      // (near_first, summed over its calls)
    int64_t place = 0;       // (the place lambda, hooks included)
    int64_t hooks = 0;       // (of it: hit::place, hit::tally, hrec::place)
    int64_t flush = 0;       // (the instances' upload and hit::flush, hrec::flush)
    int64_t total = 0;       // (scene_tlas)
    int64_t cloth_keep = 0;  // (ours: the unseen swaying draws placed from their last capture)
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

/// The top level's own span: also told to the hook it ran inside
struct TotalSpan {
    int64_t& into;
    int64_t t0;
    bool live;
    TotalSpan(int64_t& to, bool enabled) : into(to), t0(enabled ? prof_now() : 0), live(enabled) {}
    ~TotalSpan() {
        if (!live) return;
        const int64_t dt = prof_now() - t0;
        into += dt, nested() += dt;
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
