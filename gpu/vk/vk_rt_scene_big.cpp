// The scene's biggest instances (vk_rt_scene_big.h, docs/ray-tracing.md, Big geometry). Reads and tells only; the one thing it changes is which instances the top level has, for the
// leave list, which is off by default.
#include "vk_rt_scene_big.h"

#include <algorithm>
#include <atomic>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "rt_scene_big_policy.h"
#include "vk_internal.h"

namespace mkwvk::rt::big {
namespace {

namespace pol = rt_big;

struct Item {
    pol::Entry e;
    Geom g;
    bool has_geom = false;
};

struct State {
    std::mutex mu;
    std::unordered_map<uint64_t, pol::Rec> recs;        // (what each geometry's draws were, all frames)
    std::unordered_map<uint64_t, pol::Box> boxes;       // (a geometry's box in its own space, read once; not ok: it does not read)
    std::vector<Item> now;                              // (the frame's instances, until the next top level)
    pol::Live live;                                     // (the leave list and the probes' points: the switches', then the control file's)
    std::vector<Item> held;                             // (the list of the frame the sun probes were asked in)
    bool overflow = false;                              // (the frame's list outgrew its room: its numbers no longer match the top level's)
    bool held_ok = false;
    float eye[3]{};
    bool eye_ok = false;
    uint64_t left = 0, frames = 0;          // (since the last report)
    uint64_t left_total = 0;
    uint64_t last_frames = 0;
    std::string ctl_last;
    bool ctl_seen = false;
};
State& st() {
    static State s;
    return s;
}

size_t top_count() {
    static const size_t n = [] {
        const char* e = getenv("RX_VK_RT_SCENE_BIG");
        const long v = e ? std::strtol(e, nullptr, 10) : 0;
        return static_cast<size_t>(std::clamp<long>(v, 0, 64));
    }();
    return n;
}
std::atomic<bool> g_live_active{false};   // (the control file's words now: a leave rule or sun probes)
const char* ctl_path() {
    static const char* const p = [] {
        const char* e = getenv("RX_VK_RT_SCENE_CTL");
        return e && *e ? e : nullptr;
    }();
    return p;
}
const std::string& who_env() {
    static const std::string s = [] {
        const char* e = getenv("RX_VK_RT_SCENE_WHO");
        return std::string(e ? e : "");
    }();
    return s;
}
/// The frame's instances are listed (their numbers are the top level's): for the report, and for the sun probes' answers
bool collecting() { return top_count() || ctl_path() || !who_env().empty(); }
const std::string& leave_env() {
    static const std::string s = [] {
        const char* e = getenv("RX_VK_RT_SCENE_LEAVE");
        return std::string(e ? e : "");
    }();
    return s;
}

/// The leave list from the environment, once, with what was wrong in it said
void env_leave(State& S) {
    static bool done = false;
    if (done) return;
    done = true;
    int bad = 0;
    S.live.leave = pol::parse_leave(leave_env(), &bad);
    if (bad) logf("vk: rt scene big: RX_VK_RT_SCENE_LEAVE: %d words are not keys (hex, prog:<hex>, mesh, nobox or class:<mask>), skipped", bad);
    if (!S.live.leave.empty()) logf("vk: rt scene big: %zu geometries (%zu programs%s%s%s) are left out of the top level (RX_VK_RT_SCENE_LEAVE)", S.live.leave.geo.size(), S.live.leave.prog.size(),
                                    S.live.leave.mesh ? ", every mesh-shader instance" : "", S.live.leave.nobox ? ", every instance with no box" : "", S.live.leave.classes ? ", classes" : "");
    S.live.who = pol::parse_points(who_env());
    if (S.live.who.n) logf("vk: rt scene big: %d sun probes (RX_VK_RT_SCENE_WHO)", S.live.who.n);
}

/// The box of a geometry in its own space: up to kSamples of the indices its draw names, and the vertices they name
pol::Box read_box(const Geom& g) {
    pol::Box b;
    if (g.count < 3 || !g.stride || !g.vbuf || !g.ibuf || g.itype < 1 || g.itype > 2) return b;
    const uint32_t isz = 1u << g.itype, unit = g.half ? 2 : 4, count = static_cast<uint32_t>(g.count);
    if (g.pos + 3 * unit > g.stride) return b;
    const uint64_t verts = g.vsize / g.stride;
    const uint32_t reads = std::min<uint32_t>(count, pol::kSamples + 1);   // (evenly, the first index and the last included)
    for (uint32_t k = 0; k < reads; k++) {
        const uint32_t i = reads == count ? k : static_cast<uint32_t>(static_cast<uint64_t>(k) * (count - 1) / (reads - 1));
        uint32_t index = 0;
        if (!ub_read(g.ibuf + static_cast<uint64_t>(i) * isz, &index, isz)) return pol::Box{};
        if (isz == 2) index &= 0xffffu;
        const int64_t v = static_cast<int64_t>(index) + g.base_vertex;
        if (v < 0 || static_cast<uint64_t>(v) >= verts) continue;
        uint8_t raw[12];
        if (!ub_read(g.vbuf + static_cast<uint64_t>(v) * g.stride + g.pos, raw, 3 * unit)) return pol::Box{};
        float p[3];
        bool finite = true;
        for (int k = 0; k < 3; k++) {
            if (g.half) {
                uint16_t h;
                std::memcpy(&h, raw + 2 * k, 2);
                p[k] = pol::half_to_float(h);
            } else {
                std::memcpy(&p[k], raw + 4 * k, 4);
            }
            finite &= std::isfinite(p[k]);
        }
        if (finite) b.add(p);
    }
    return b;
}

/// The box of an item in the world, its geometry's own read once
void box_of(State& S, Item& it) {
    if (!it.has_geom) return;
    auto f = S.boxes.find(it.e.key);
    if (f == S.boxes.end()) {
        if (S.boxes.size() >= pol::kKeysMax) S.boxes.clear();
        f = S.boxes.emplace(it.e.key, read_box(it.g)).first;
    }
    it.e.box = pol::world_box(f->second, it.e.m);
}

const pol::Box* local_box(State& S, uint64_t key, const Geom& g) {
    auto f = S.boxes.find(key);
    if (f == S.boxes.end()) {
        if (S.boxes.size() >= pol::kKeysMax) S.boxes.clear();
        f = S.boxes.emplace(key, read_box(g)).first;
    }
    return &f->second;
}

const pol::Rec* rec_of(const State& S, uint64_t key) {
    const auto f = S.recs.find(key);
    return f == S.recs.end() ? nullptr : &f->second;
}

/// A draw of the geometry was by the program
bool drawn_by(const pol::Rec* r, uint64_t program) {
    if (!r || !program) return false;
    for (uint8_t i = 0; i < r->n; i++)
        if (r->sigs[i].program == program) return true;
    return false;
}

void read_ctl(State& S) {
    const char* path = ctl_path();
    if (!path) return;
    char text[4096]{};
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    const std::string now(text, n);
    if (S.ctl_seen && now == S.ctl_last) return;
    S.ctl_seen = true, S.ctl_last = now;
    const bool before_active = !S.live.leave.empty() || S.live.who.n > 0;
    const bool changed_words = pol::apply_text(now, S.live);
    g_live_active.store(!S.live.leave.empty() || S.live.who.n > 0, std::memory_order_relaxed);
    if (before_active != (!S.live.leave.empty() || S.live.who.n > 0))
        logf("vk: rt scene big: the control file %s a leave rule or sun probes: the instance store is %s (it lists instances by number only while there is one)", before_active ? "has no" : "now has", before_active ? "back on" : "off");
    if (changed_words)
        logf("vk: rt scene big: the control file now leaves %zu geometries and %zu programs out of the top level%s%s%s, and has %d sun probes", S.live.leave.geo.size(), S.live.leave.prog.size(),
             S.live.leave.mesh ? ", every mesh-shader instance" : "", S.live.leave.nobox ? ", every instance with no box" : "", S.live.leave.classes ? ", classes" : "", S.live.who.n);
}

void report(State& S) {
    const size_t n = top_count();
    if (!n) return;
    const uint64_t frames = S.frames - S.last_frames;
    S.last_frames = S.frames;
    for (Item& it : S.now) box_of(S, it);
    std::unordered_map<uint64_t, uint32_t> copies;
    std::vector<pol::Entry> all;
    all.reserve(S.now.size());
    size_t boxed = 0;
    for (const Item& it : S.now) copies[it.e.key]++;
    for (const Item& it : S.now) {
        all.push_back(it.e);
        all.back().copies = copies[it.e.key];
        boxed += it.e.box.ok();
    }
    logf("vk: rt scene big: the frame's top level has %zu instances (%zu with a box read; the others are terrain, skinned or mesh-shader draws, or do not read), the camera at %.2f %.2f %.2f; "
         "%llu left out by the leave list in %llu frames since the last line; the %zu largest by extent, the %zu largest above the camera, the %zu with no box and the most triangles",
         all.size(), boxed, static_cast<double>(S.eye[0]), static_cast<double>(S.eye[1]), static_cast<double>(S.eye[2]), static_cast<unsigned long long>(S.left),
         static_cast<unsigned long long>(frames), n, n, n);
    const auto list = [&](const char* title, const std::vector<size_t>& ix) {
        logf("vk: rt scene big: %s: %zu", title, ix.size());
        size_t rank = 0;
        for (const size_t i : ix) logf("vk: rt scene big:   %s", pol::describe(++rank, all[i], rec_of(S, all[i].mesh ? all[i].program : all[i].key)).c_str());
    };
    list("largest", pol::top_n(all, n, false, 0.0f));
    if (S.eye_ok) list("largest above the camera (lowest point higher than the eye)", pol::top_n(all, n, true, S.eye[1]));
    list("with no box (terrain, skinned and mesh-shader draws), the most triangles", pol::top_unboxed(all, n));
    S.left = 0;
}

}  // namespace

bool wanted() {
    static const bool w = top_count() || ctl_path() || !leave_env().empty() || !who_env().empty();
    return w;
}

bool active() {
    static const bool env = top_count() || !leave_env().empty() || !who_env().empty();
    return env || g_live_active.load(std::memory_order_relaxed);
}

void drew(uint64_t key, uint64_t program, uint8_t pass, bool blend, bool depth_write, bool depth_test, uint32_t indices, bool mesh) {
    if (!wanted() || !key) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    const auto f = S.recs.find(key);
    if (f == S.recs.end() && S.recs.size() >= pol::kKeysMax) return;
    pol::Sig sig;
    sig.program = program, sig.pass = pass, sig.blend = blend, sig.depth_write = depth_write, sig.depth_test = depth_test;
    pol::add_draw(S.recs[key], sig, indices, mesh);
}

bool world_box(uint64_t key, const Geom& g, const float m[12], float lo[3], float hi[3]) {
    State& S = st();
    std::lock_guard lk(S.mu);
    const pol::Box w = pol::world_box(*local_box(S, key, g), m);
    if (!w.ok()) return false;
    for (int k = 0; k < 3; k++) lo[k] = w.lo[k], hi[k] = w.hi[k];
    return true;
}

Verdict place(const Placed& p) {
    if (!wanted() || !active()) return Verdict::kKeep;   // (an idle control file: nothing to leave, nothing to list)
    State& S = st();
    std::lock_guard lk(S.mu);
    env_leave(S);
    const pol::Rec* r = rec_of(S, p.mesh ? p.program : p.key);
    Item it;
    it.e.key = p.key, it.e.program = p.program, it.e.tris = p.tris, it.e.mask = p.mask;
    it.e.mesh = p.mesh, it.e.terrain = p.terrain, it.e.skinned = p.skinned, it.e.cascade = p.cascade, it.e.late = p.late, it.e.shown = p.shown, it.e.kept = p.kept;
    it.e.cut_tex = p.cut_tex, it.e.thr_raw = p.thr_raw, it.e.thr_used = p.thr_used, it.e.age = p.age;
    it.e.fade_share = p.fade_share, it.e.fade_near = p.fade_near, it.e.fade_far = p.fade_far, it.e.fade_words = p.fade_words, it.e.fade_hidden = p.fade_hidden;
    std::memcpy(it.e.m, p.m, sizeof it.e.m);
    it.g = p.g, it.has_geom = p.has_geom && !p.terrain && !p.skinned && !p.mesh;
    const pol::Leave& l = S.live.leave;
    if (!l.empty()) {
        if (l.nobox) box_of(S, it);
        if (pol::leaves(l, p.key, p.mesh, it.e.box.ok(), p.mask) || (p.program && l.prog.count(p.program)) ||
            (r && std::any_of(l.prog.begin(), l.prog.end(), [&](uint64_t k) { return drawn_by(r, k); }))) {
            S.left++, S.left_total++;
            return Verdict::kLeft;
        }
    }
    if (collecting()) {
        if (S.now.size() < 200000) S.now.push_back(it);
        else S.overflow = true;
    }
    return Verdict::kKeep;
}

void frame(const float eye[3], bool eye_ok) {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    S.now.clear();
    S.overflow = false;
    S.frames++;
    S.eye_ok = eye_ok;
    if (eye_ok) std::memcpy(S.eye, eye, sizeof S.eye);
}

void present(uint64_t presents) {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    env_leave(S);
    if (presents % 30 == 0) read_ctl(S);
    if (presents % 600 == 0) report(S);
}

void hold() {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    S.held = S.now;
    S.held_ok = !S.overflow;
}

std::string describe_held(uint32_t instance) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.held_ok || instance >= S.held.size()) return "(not in the list of that frame's instances)";
    Item& it = S.held[instance];
    box_of(S, it);
    return pol::describe(0, it.e, rec_of(S, it.e.mesh ? it.e.program : it.e.key));
}

int who_points(float out[8][2]) {
    if (!wanted()) return 0;
    State& S = st();
    std::lock_guard lk(S.mu);
    env_leave(S);
    for (int i = 0; i < S.live.who.n; i++) out[i][0] = S.live.who.p[i][0], out[i][1] = S.live.who.p[i][1];
    return S.live.who.n;
}

}  // namespace mkwvk::rt::big
