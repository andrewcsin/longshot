// Lantern lights (vk_rt_emitters.h, rt_emitters_policy.h): the list of lights made from the lanterns' glow, kept between frames. The hook is
// lit_draw, called for each lit draw of the scene; everything else is the policy's. Nothing here runs unless RX_VK_RT_EMITTERS (on with the lamp
// list, RX_VK_RT_LIGHTS) says so: the hook's caller asks wanted(), one load.
#include "vk_rt_emitters.h"

#include <cstdlib>
#include <cstring>
#include <mutex>

#include "vk_shader.h"
#include "vk_texture.h"

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::emitters {
namespace {

struct State {
    std::mutex mu;
    rt_emitters::List list;
    rt_emitters::Stats stats;
    uint64_t frame = ~0ull, frames = 0;   // (the frame of the last lit draw; frames seen since the last status line)
    uint32_t told_first = 0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: draws may come while the process leaves)
    return s;
}

/// The status line, every kLogEvery frames with a lit draw: what the lit draws were taken or refused as, the list's size, the brightest light
void tell(State& S, uint64_t frame) {
    const rt_emitters::Stats& n = S.stats;
    char line[600];
    int at = std::snprintf(line, sizeof line, "vk: rt emitters: frame %llu: %llu lit draws, %llu lantern draws (%llu new lights, %llu merged), refused:",
                           static_cast<unsigned long long>(frame), static_cast<unsigned long long>(n.lit_draws),
                           static_cast<unsigned long long>(n.verdicts[rt_emitters::kTaken]), static_cast<unsigned long long>(n.created),
                           static_cast<unsigned long long>(n.merged));
    for (uint32_t v = 1; v < rt_emitters::kVerdicts && at > 0 && static_cast<size_t>(at) < sizeof line; v++)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %llu", rt_emitters::verdict_name(v),
                            static_cast<unsigned long long>(n.verdicts[v]));
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; %zu lights held (cap %u, %llu aged out)", S.list.size(), rt_emitters::kCap,
                            static_cast<unsigned long long>(n.aged));
    if (const rt_emitters::Emitter* b = S.list.brightest(); b && at > 0 && static_cast<size_t>(at) < sizeof line)
        std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; brightest colour %.4g %.4g %.4g at %.2f %.2f %.2f radius %.3f range %.2f",
                      static_cast<double>(b->colour[0]), static_cast<double>(b->colour[1]), static_cast<double>(b->colour[2]),
                      static_cast<double>(b->place[0]), static_cast<double>(b->place[1]), static_cast<double>(b->place[2]), static_cast<double>(b->radius),
                      static_cast<double>(b->range));
    logf("%s", line);
    S.stats = {};
}

}  // namespace

const rt_emitters::Tuning& tuning() {
    static const rt_emitters::Tuning t = rt_emitters::tuning_from(lights_on(), getenv("RX_VK_RT_EMITTERS"), getenv("RX_VK_RT_EMITTER_GAIN"),
                                                                  getenv("RX_VK_RT_EMITTER_CUTOFF"), getenv("RX_VK_RT_EMITTER_RANGE"),
                                                                  getenv("RX_VK_RT_EMITTER_KEEP"));
    return t;
}

void lit_draw(const NvnState& s, const Program& p) {
    const Stage* fs = nullptr;
    for (const Stage& stage : p.stages)
        if (stage.nvn_stage == 1) fs = &stage;
    if (!fs) return;   // (a depth-only draw of the geometry: the lit one has the fragment stage)
    const rt_emitters::Tuning& t = tuning();
    State& S = st();
    std::lock_guard lk(S.mu);
    const uint64_t frame = texture_frame_no();
    if (frame != S.frame) {
        S.frame = frame;
        S.stats.aged += S.list.age(frame, t.keep);
        if (++S.frames >= rt_emitters::kLogEvery) S.frames = 0, tell(S, frame);
    }
    S.stats.lit_draws++;
    // (the family: its fragment stage's constant buffer 5, as emission_note reads it; a stage that does not use that buffer is no draw of it)
    const uint32_t used = fs->info.constant_buffer_used_sizes[5];
    if (used < 65536) return void(S.stats.verdicts[rt_emitters::kNotFamily]++);
    const auto word = [&](uint32_t i) {
        const uint32_t u = stage_cbuf_word(s, *fs, 5, i * 4);
        float f;
        std::memcpy(&f, &u, 4);
        return std::isfinite(f) ? f : 0.0f;
    };
    const auto mask_bound = [&](uint32_t k) {
        for (const auto& td : fs->info.texture_descriptors)
            if (td.cbuf_index == 2 && td.cbuf_offset == rt_emitters::mask_offset(k) && td.type == Shader::TextureType::Color2D) return true;
        return false;
    };
    rt_emitters::Glow glow;
    if (const rt_emitters::Verdict v = rt_emitters::classify(used, word, mask_bound, glow); v != rt_emitters::kTaken) return void(S.stats.verdicts[v]++);
    // (the object's matrix and origin, from the draw's object block as the scene's instances take them: 3 x 4 row major, the origin at 0x40 added to its
    // last column. Draws of several instances never get here: the scene refuses them before it notes a material)
    const nvn_p_bind_buf& object = s.ubo[0][1];
    float block[19];
    if (!object.addr || object.size < sizeof block || !ub_read(object.addr, block, sizeof block)) return void(S.stats.verdicts[rt_emitters::kTransform]++);
    float m[12];
    std::memcpy(m, block, sizeof m);
    m[3] += block[16], m[7] += block[17], m[11] += block[18];
    rt_emitters::Emitter e;
    if (!rt_emitters::make(glow, m, t, e)) return void(S.stats.verdicts[rt_emitters::kTransform]++);
    const rt_emitters::Verdict v = S.list.note(frame, e, S.stats);
    S.stats.verdicts[v]++;
    if (v != rt_emitters::kTaken) return;
    if (S.told_first++ < 20)
        logf("vk: rt emitters: lantern light at %.2f %.2f %.2f: colour %.4g %.4g %.4g, radius %.3f m, range %.2f m (c5: intensity %g, power %g, radius %g, "
             "colour row %u, mask texture %u; object scale %.4g)",
             static_cast<double>(e.place[0]), static_cast<double>(e.place[1]), static_cast<double>(e.place[2]), static_cast<double>(e.colour[0]),
             static_cast<double>(e.colour[1]), static_cast<double>(e.colour[2]), static_cast<double>(e.radius), static_cast<double>(e.range),
             static_cast<double>(glow.intensity), static_cast<double>(glow.power), static_cast<double>(glow.radius), glow.j, glow.k,
             static_cast<double>(rt_emitters::scale_of(m)));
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
