// Lantern lights (vk_rt_emitters.h, rt_emitters_policy.h): the glows of the lanterns' family kept by geometry, and the list of lights made where the scene
// places that geometry. The hooks are glow (a lit draw), place (a top level's instance) and refused (a lit draw the scene left out); everything else is
// the policy's. Nothing here runs unless RX_VK_RT_EMITTERS (on with the lamp list, RX_VK_RT_LIGHTS) says so: the callers ask wanted(), one load.
#include "vk_rt_emitters.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "vk_shader.h"
#include "vk_texture.h"

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::emitters {
namespace {

struct Known {
    rt_emitters::Glow glow;
    uint32_t slot = 0;
    float last_scale[3]{};
    uint64_t seen = 0;
};

struct State {
    std::mutex mu;
    rt_emitters::List list;
    rt_emitters::Stats stats;
    std::unordered_map<uint64_t, Known> glows;   // (by the geometry's hash)
    std::vector<std::pair<std::string, uint64_t>> left;   // (family draws the scene left out, by its reason, since the last status line)
    uint64_t frame = ~0ull, frames = 0;   // (the frame of the last hook call; frames seen since the last status line)
    uint32_t told_first = 0, told_dump = 0, told_left = 0, told_placed = 0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: draws may come while the process leaves)
    return s;
}

/// RX_VK_RT_EMITTERS_LOG=<n>: how many family draws, refused ones and placements are told in full (0: none)
uint32_t log_most() {
    static const uint32_t n = [] {
        const char* e = getenv("RX_VK_RT_EMITTERS_LOG");
        const int v = e && *e ? std::atoi(e) : 0;
        return static_cast<uint32_t>(v > 0 ? (v < 1000 ? v : 1000) : 0);
    }();
    return n;
}

/// The status line, every kLogEvery frames with a hook call: the glows taken or refused, instances placed, the list's size, the brightest light
void tell(State& S, uint64_t frame) {
    const rt_emitters::Stats& n = S.stats;
    char line[900];
    int at = std::snprintf(line, sizeof line,
                           "vk: rt emitters: frame %llu: %llu lit draws of the family (%llu taken as glows, %llu geometries known), %llu instances placed (%llu new lights, "
                           "%llu merged), refused:",
                           static_cast<unsigned long long>(frame), static_cast<unsigned long long>(n.lit_draws),
                           static_cast<unsigned long long>(n.verdicts[rt_emitters::kTaken]), static_cast<unsigned long long>(S.glows.size()),
                           static_cast<unsigned long long>(n.placed), static_cast<unsigned long long>(n.created), static_cast<unsigned long long>(n.merged));
    for (uint32_t v = 1; v < rt_emitters::kVerdicts && at > 0 && static_cast<size_t>(at) < sizeof line; v++)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %llu", rt_emitters::verdict_name(v),
                            static_cast<unsigned long long>(n.verdicts[v]));
    if (at > 0 && static_cast<size_t>(at) < sizeof line) at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; left out by the scene:");
    for (const auto& kv : S.left)
        if (at > 0 && static_cast<size_t>(at) < sizeof line)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %llu", kv.first.c_str(), static_cast<unsigned long long>(kv.second));
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; %zu lights held (cap %u, %llu aged out)", S.list.size(), rt_emitters::kCap,
                            static_cast<unsigned long long>(n.aged));
    if (const rt_emitters::Emitter* b = S.list.brightest(); b && at > 0 && static_cast<size_t>(at) < sizeof line)
        std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; brightest (before the mask) colour %.4g %.4g %.4g at %.2f %.2f %.2f radius %.3f range %.2f slot %u",
                      static_cast<double>(b->colour[0]), static_cast<double>(b->colour[1]), static_cast<double>(b->colour[2]),
                      static_cast<double>(b->place[0]), static_cast<double>(b->place[1]), static_cast<double>(b->place[2]), static_cast<double>(b->radius),
                      static_cast<double>(b->range), b->slot);
    logf("%s", line);
    S.stats = {};
    S.left.clear();
}

/// A new frame: old lights and glows go, the status line comes (S.mu held)
void frame_begin(State& S, uint64_t frame) {
    if (frame == S.frame) return;
    S.frame = frame;
    S.stats.aged += S.list.age(frame, tuning().keep);
    if (S.glows.size() >= rt_emitters::kGlows)
        for (auto it = S.glows.begin(); it != S.glows.end();) it = frame - it->second.seen > rt_emitters::kGlowKeep ? S.glows.erase(it) : std::next(it);
    if (++S.frames >= rt_emitters::kLogEvery) S.frames = 0, tell(S, frame);
}

/// RX_VK_RT_EMITTERS_LOG: a draw's vertex stage's constant buffers and the first 24 words of each candidate block as floats, to settle the layout by a
/// run: the bindings the draw has (the vertex stage's ubo[0][0..15], as the scene's object block is s.ubo[0][1]) and the stage's own constant buffers by
/// their index (stage_cbuf_word, as the lit programs read them)
void dump(const NvnState& s, const Program& p, const char* what) {
    for (const Stage& stage : p.stages) {
        if (stage.nvn_stage != 0) continue;
        char line[1200];
        int at = std::snprintf(line, sizeof line, "vk: rt emitters: %s: program %016llx vertex stage: constant buffers used (index:bytes):", what,
                               static_cast<unsigned long long>(p.key));
        for (uint32_t i = 0; i < 16 && at > 0 && static_cast<size_t>(at) < sizeof line - 40; i++)
            if (stage.info.constant_buffer_mask & (1u << i))
                at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %u:%u", i, stage.info.constant_buffer_used_sizes[i]);
        logf("%s", line);
        for (uint32_t i = 0; i < 16; i++) {
            if (!(stage.info.constant_buffer_mask & (1u << i))) continue;
            at = std::snprintf(line, sizeof line, "vk: rt emitters: %s: program %016llx vertex stage cbuf %u words 0-23:", what,
                               static_cast<unsigned long long>(p.key), i);
            const uint32_t words = std::min<uint32_t>(24, stage.info.constant_buffer_used_sizes[i] / 4);
            for (uint32_t w = 0; w < words && at > 0 && static_cast<size_t>(at) < sizeof line - 24; w++) {
                const uint32_t u = stage_cbuf_word(s, stage, i, w * 4);
                float f;
                std::memcpy(&f, &u, 4);
                at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %g", static_cast<double>(f));
            }
            logf("%s", line);
        }
    }
    for (uint32_t b = 0; b < 16; b++) {
        const nvn_p_bind_buf& u = s.ubo[0][b];
        if (!u.addr) continue;
        float w[24]{};
        const bool ok = ub_read(u.addr, w, std::min<uint64_t>(u.size, sizeof w));
        char line[1200];
        int at = std::snprintf(line, sizeof line, "vk: rt emitters: %s: program %016llx binding ubo[0][%u] %llu bytes%s, words 0-23:", what,
                               static_cast<unsigned long long>(p.key), b, static_cast<unsigned long long>(u.size), ok ? "" : " (unreadable)");
        for (uint32_t i = 0; i < 24 && ok && at > 0 && static_cast<size_t>(at) < sizeof line - 24; i++)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %g", static_cast<double>(w[i]));
        logf("%s", line);
    }
}

}  // namespace

const rt_emitters::Tuning& tuning() {
    static const rt_emitters::Tuning t = rt_emitters::tuning_from(lights_on(), getenv("RX_VK_RT_EMITTERS"), getenv("RX_VK_RT_EMITTER_GAIN"),
                                                                  getenv("RX_VK_RT_EMITTER_CUTOFF"), getenv("RX_VK_RT_EMITTER_RANGE"),
                                                                  getenv("RX_VK_RT_EMITTER_KEEP"), getenv("RX_VK_RT_EMITTER_MAX"));
    return t;
}

namespace {
/// The family's test on a fragment stage (emission_note's, by the policy): the glow, or why not
rt_emitters::Verdict classify_stage(const NvnState& s, const Stage& fs, rt_emitters::Glow& glow) {
    const uint32_t used = fs.info.constant_buffer_used_sizes[5];
    const auto word = [&](uint32_t i) {
        const uint32_t u = stage_cbuf_word(s, fs, 5, i * 4);
        float f;
        std::memcpy(&f, &u, 4);
        return std::isfinite(f) ? f : 0.0f;
    };
    const auto mask_bound = [&](uint32_t k) {
        for (const auto& td : fs.info.texture_descriptors)
            if (td.cbuf_index == 2 && td.cbuf_offset == rt_emitters::mask_offset(k) && td.type == Shader::TextureType::Color2D) return true;
        return false;
    };
    return rt_emitters::classify(used, word, mask_bound, glow);
}
}  // namespace

void glow(uint64_t geo, const NvnState& s, const Program& p, const Stage& fs, uint32_t slot, const float* last_scale) {
    State& S = st();
    std::lock_guard lk(S.mu);
    const uint64_t frame = texture_frame_no();
    frame_begin(S, frame);
    S.stats.lit_draws++;
    rt_emitters::Glow g;
    if (const rt_emitters::Verdict v = classify_stage(s, fs, g); v != rt_emitters::kTaken) return void(S.stats.verdicts[v]++);
    if (S.glows.size() >= rt_emitters::kGlows && !S.glows.count(geo)) return void(S.stats.verdicts[rt_emitters::kCapped]++);
    S.stats.verdicts[rt_emitters::kTaken]++;
    Known& k = S.glows[geo];
    k.glow = g, k.slot = slot, k.seen = frame;
    for (int i = 0; i < 3; i++) k.last_scale[i] = last_scale ? last_scale[i] : 0.0f;
    if (S.told_dump < log_most()) S.told_dump++, dump(s, p, "family draw");
    if (S.told_first++ < 20)
        logf("vk: rt emitters: glow of geometry %016llx, material slot %u: c5 intensity %g, power %g, radius %g, colour row %u (%g %g %g), mask texture %u, point %g %g %g; "
             "emission scale %g %g %g",
             static_cast<unsigned long long>(geo), slot, static_cast<double>(g.intensity), static_cast<double>(g.power), static_cast<double>(g.radius), g.j,
             static_cast<double>(g.colour[0]), static_cast<double>(g.colour[1]), static_cast<double>(g.colour[2]), g.k, static_cast<double>(g.point[0]),
             static_cast<double>(g.point[1]), static_cast<double>(g.point[2]), static_cast<double>(k.last_scale[0]), static_cast<double>(k.last_scale[1]),
             static_cast<double>(k.last_scale[2]));
}

void place(uint64_t geo, const float* m) {
    State& S = st();
    std::lock_guard lk(S.mu);
    const auto it = S.glows.find(geo);
    if (it == S.glows.end()) return;
    const uint64_t frame = texture_frame_no();
    frame_begin(S, frame);
    const Known& k = it->second;
    if (frame - k.seen > rt_emitters::kGlowKeep) return;
    rt_emitters::Emitter e;
    if (!rt_emitters::make(k.glow, m, tuning(), k.slot, k.last_scale, e)) return void(S.stats.verdicts[rt_emitters::kTransform]++);
    S.stats.placed++;
    if (S.list.note(frame, e, S.stats) != rt_emitters::kTaken) return void(S.stats.verdicts[rt_emitters::kCapped]++);
    if (S.told_placed++ < std::max<uint32_t>(log_most(), 12))
        logf("vk: rt emitters: instance of geometry %016llx placed at %.2f %.2f %.2f (matrix %g %g %g %g | %g %g %g %g | %g %g %g %g): light colour %.4g %.4g %.4g "
             "before the mask, radius %.3f m, range %.2f m, slot %u",
             static_cast<unsigned long long>(geo), static_cast<double>(e.place[0]), static_cast<double>(e.place[1]), static_cast<double>(e.place[2]),
             static_cast<double>(m[0]), static_cast<double>(m[1]), static_cast<double>(m[2]), static_cast<double>(m[3]), static_cast<double>(m[4]),
             static_cast<double>(m[5]), static_cast<double>(m[6]), static_cast<double>(m[7]), static_cast<double>(m[8]), static_cast<double>(m[9]),
             static_cast<double>(m[10]), static_cast<double>(m[11]), static_cast<double>(e.colour[0]), static_cast<double>(e.colour[1]),
             static_cast<double>(e.colour[2]), static_cast<double>(e.radius), static_cast<double>(e.range), e.slot);
}

void refused(const NvnState& s, const Program& p, const char* why, uint32_t instances, int32_t count) {
    const Stage* fs = nullptr;
    for (const Stage& stage : p.stages)
        if (stage.nvn_stage == 1) fs = &stage;
    if (!fs || fs->info.constant_buffer_used_sizes[5] < 65536) return;   // (not the family, or no fragment stage: the depth-only draw of it)
    State& S = st();
    std::lock_guard lk(S.mu);
    frame_begin(S, texture_frame_no());
    rt_emitters::Glow g;
    if (classify_stage(s, *fs, g) != rt_emitters::kTaken) return;
    bool found = false;
    for (auto& kv : S.left)
        if (kv.first == why) kv.second++, found = true;
    if (!found && S.left.size() < 12) S.left.emplace_back(why, 1);
    if (S.told_left++ < std::max<uint32_t>(log_most(), 8)) {
        logf("vk: rt emitters: a lit draw of the family left out by the scene (%s): program %016llx, %u instances, %d indices; c5 intensity %g, power %g, radius %g, "
             "colour row %u, mask texture %u", why, static_cast<unsigned long long>(p.key), instances, count, static_cast<double>(g.intensity),
             static_cast<double>(g.power), static_cast<double>(g.radius), g.j, g.k);
        if (log_most()) dump(s, p, "refused family draw");
    }
}

void pick(const float eye[3], uint32_t slots, std::vector<rt_lights::GpuLight>& out) {
    State& S = st();
    std::vector<rt_emitters::Emitter> chosen;
    {
        std::lock_guard lk(S.mu);
        S.list.pick(eye, slots, chosen);
    }
    out.clear();
    for (const rt_emitters::Emitter& e : chosen) out.push_back(rt_emitters::gpu_light(e));
}

uint32_t held() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return static_cast<uint32_t>(S.list.size());
}

}   // namespace mkwvk::rt::emitters
