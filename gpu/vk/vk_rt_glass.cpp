// Window glass that lets rays through (vk_rt_glass.h, rt_glass_policy.h, docs/ray-tracing.md, Emission and openings). The emitters tell which programs draw windows (note_program); the scene asks
// passes() for each instance it makes and gives a pane of such a program instance mask 0 under `glasspass=all`, so that no ray takes it: the sun and the sky come in through the temple's windows.
// The word is the lamp shadows' control file's (RX_VK_RT_LAMPS_CTL, read once a frame here, the others are theirs), RX_VK_RT_GLASSPASS at the start. Off, each call is a lock and a set look-up.
#include "vk_rt_glass.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "rt_glass_policy.h"
#include "vk_internal.h"

namespace mkwvk::rt::glass {
namespace {

struct State {
    std::mutex mu;
    rt_glass::Live live{rt_glass::mode_from(getenv("RX_VK_RT_GLASSPASS")), {}};
    std::unordered_set<uint64_t> windows;   // (the programs the emitters found: a flat lit pane whose colour depends on the view)
    std::string last_ctl;
    bool dirty = true;                       // (a rule that sets masks changed: poll says so once)
    std::unordered_set<uint64_t> picked;     // (programs `glasspick=` added: kept apart from glassprog's list)
    std::unordered_set<uint64_t> picked_geometry;   // (the geometries of the instances picked: the glass of a pick as the emitters' draws know it)
    struct Inst { uint64_t program = 0, geometry = 0; uint32_t mask = 0, triangles = 0; char kind = 0; };
    std::vector<Inst> insts;                 // (by row of the top level, while probing)
    bool probing = false, pick_now = false;
    std::atomic<uint8_t> ray_mask{0x9f};
    std::atomic<uint64_t> placed_now{0}, left_now{0};
    uint64_t placed_last = 0, left_last = 0, placed_max = 0, left_max = 0;
    float pick_x = -1.0f, pick_y = -1.0f;
    uint64_t passed_frame = 0, passed_now = 0, passed_last = 0, instances_total = 0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
}

}  // namespace

void note_program(uint64_t program) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.windows.insert(program).second) return;
    if (rt_glass::passes_under(S.live.mode)) S.dirty = true;   // (its instances placed before are written again)
    logf("vk: rt glass: program %016llx is a window program (a flat lit pane whose colour depends on the view): %zu known", static_cast<unsigned long long>(program), S.windows.size());
}

bool poll() {
    State& S = st();
    std::lock_guard lk(S.mu);
    static const char* const path = getenv("RX_VK_RT_LAMPS_CTL");
    if (path && *path) {
        char text[256]{};
        if (FILE* f = fopen(path, "rb")) {
            const size_t n = fread(text, 1, sizeof text - 1, f);
            fclose(f);
            if (S.last_ctl != std::string(text, n)) {
                S.last_ctl.assign(text, n);
                const float before_x = S.live.pick_x, before_y = S.live.pick_y;
                rt_glass::Live now = S.live;
                if (rt_glass::apply_text(S.last_ctl, now)) {
                    S.live = now;
                    S.dirty = true;
                    if (S.live.pick_x >= 0.0f && (S.live.pick_x != before_x || S.live.pick_y != before_y)) {
                        S.pick_now = true, S.pick_x = S.live.pick_x, S.pick_y = S.live.pick_y;
                        logf("vk: rt glass: glasspick (%.3f, %.3f): the path mode's probe looks at that pixel; the program under it is added to the glass set", static_cast<double>(S.pick_x), static_cast<double>(S.pick_y));
                    } else if (S.live.pick_x < 0.0f) S.pick_now = false;
                    std::string extra;
                    for (const uint64_t p : S.live.extra) {
                        char b[24];
                        std::snprintf(b, sizeof b, "%s%016llx", extra.empty() ? "" : ",", static_cast<unsigned long long>(p));
                        extra += b;
                    }
                    logf("vk: rt glass: glasspass is now %s, extra window programs: %s", rt_glass::mode_name(S.live.mode), extra.empty() ? "none" : extra.c_str());
                }
            }
        }
    }
    S.placed_last = S.placed_now.exchange(0), S.left_last = S.left_now.exchange(0);   // (the frame's counts of what the rays' mask leaves out)
    if (S.left_last > S.left_max) S.left_max = S.left_last, S.placed_max = S.placed_last;
    if (S.passed_frame != 0) S.passed_last = S.passed_now, S.passed_now = 0;   // (the frame's count restarts)
    S.passed_frame++;
    const bool changed = S.dirty;
    S.dirty = false;
    return changed;
}

bool passes(uint64_t program) {
    State& S = st();
    if (!rt_glass::passes_under(S.live.mode)) return false;   // (read without the lock: a word of a byte, the live word's only reader beside poll's writer, once a frame)
    std::lock_guard lk(S.mu);
    if (!rt_glass::passes_under(S.live.mode)) return false;
    if (!S.windows.count(program) && !S.picked.count(program) && std::find(S.live.extra.begin(), S.live.extra.end(), program) == S.live.extra.end()) return false;
    S.passed_now++, S.instances_total++;
    return true;
}

bool is_window_program(uint64_t program) {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.windows.count(program) || S.picked.count(program) || std::find(S.live.extra.begin(), S.live.extra.end(), program) != S.live.extra.end();
}

bool is_window_geometry(uint64_t geometry) {
    State& S = st();
    std::lock_guard lk(S.mu);
    return geometry && S.picked_geometry.count(geometry);
}

void set_ray_mask(uint8_t mask) {
    State& S = st();
    if (S.ray_mask.exchange(mask) == mask) return;
    std::lock_guard lk(S.mu);
    S.dirty = true, S.left_max = 0, S.placed_max = 0;
}

void note_mask(uint8_t instance_mask) {
    State& S = st();
    const uint8_t now = S.ray_mask.load(std::memory_order_relaxed);
    if (now == 0x9f) return;   // (the default: nothing counted)
    S.placed_now++;
    if ((instance_mask & 0x9f) != 0 && (instance_mask & now) == 0) S.left_now++;
}

void cards_counts(uint64_t* left, uint64_t* placed, uint64_t* left_max, uint64_t* placed_max) {
    State& S = st();
    std::lock_guard lk(S.mu);
    *left = S.left_last, *placed = S.placed_last, *left_max = S.left_max, *placed_max = S.placed_max;
}

void rules_changed() {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.dirty = true;
}

void set_probing(bool on) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.probing == on) return;
    S.probing = on;
    if (!on) S.insts.clear(), S.insts.shrink_to_fit();
    if (on) S.dirty = true;   // (the stored instances are placed again: the table of what they are made of is complete a frame later)
}

bool probing() { return st().probing; }   // (read without the lock: a bool the path mode writes once a frame, the scene reads while it places)

bool pick_pending(float* x, float* y) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.pick_now) return false;
    *x = S.pick_x, *y = S.pick_y;
    return true;
}

void note_instance(uint32_t row, uint64_t program, uint64_t geometry, uint32_t mask, uint32_t triangles, char kind) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (row >= (1u << 22)) return;
    if (row >= S.insts.size()) S.insts.resize(row + 1);
    S.insts[row] = {program, geometry, mask, triangles, kind};
}

bool instance(uint32_t row, uint64_t* program, uint64_t* geometry, uint32_t* mask, uint32_t* triangles, char* kind) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (row >= S.insts.size() || !S.insts[row].kind) return false;
    const State::Inst& i = S.insts[row];
    *program = i.program, *geometry = i.geometry, *mask = i.mask, *triangles = i.triangles, *kind = i.kind;
    return true;
}

void pick_resolve(uint32_t index) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.pick_now) return;
    S.pick_now = false;
    if (index == 0xffffffffu) {
        logf("vk: rt glass: glasspick (%.3f, %.3f): the eye's ray met no instance there (the sky, or an instance of mask 0), nothing added", static_cast<double>(S.pick_x), static_cast<double>(S.pick_y));
        return;
    }
    if (index >= S.insts.size() || !S.insts[index].kind) {
        logf("vk: rt glass: glasspick (%.3f, %.3f): instance %u is not known to the scene (placed before the probe was on): pick again in a moment", static_cast<double>(S.pick_x), static_cast<double>(S.pick_y), index);
        return;
    }
    const State::Inst& i = S.insts[index];
    S.picked_geometry.insert(i.geometry);
    const bool is_new = S.picked.insert(i.program).second;
    if (is_new) S.dirty = true;
    logf("vk: rt glass: glasspick (%.3f, %.3f): instance %u, program %016llx (glassprog=%016llx), geometry %016llx, mask %#x, %u triangles: %s; glasspass is %s%s",
         static_cast<double>(S.pick_x), static_cast<double>(S.pick_y), index, static_cast<unsigned long long>(i.program), static_cast<unsigned long long>(i.program), static_cast<unsigned long long>(i.geometry), i.mask, i.triangles,
         is_new ? "added to the glass set" : "already in the glass set", rt_glass::mode_name(S.live.mode), rt_glass::passes_under(S.live.mode) ? "" : " (set glasspass=all for it to take effect)");
}

void report() {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.windows.empty() && S.live.extra.empty() && S.live.mode == rt_glass::Mode::kOff) return;
    logf("vk: rt glass: glasspass %s; %zu window programs found by the emitters, %zu named; %llu instances had mask 0 on the last frame (%llu in all)", rt_glass::mode_name(S.live.mode),
         S.windows.size(), S.live.extra.size(), static_cast<unsigned long long>(S.passed_last), static_cast<unsigned long long>(S.instances_total));
}

}  // namespace mkwvk::rt::glass
