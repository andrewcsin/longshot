// Emitter lights (vk_rt_emitters.h, rt_emitters_policy.h): the hooks read the game's state and tell the policy's rules about it. draw (a draw into the
// scene's colour) finds the lanterns' bulbs, camera (the scene's camera each frame) says when another area is loaded, pick (the passes' list) hands out the
// lights. Nothing here runs unless RX_VK_RT_EMITTERS (on with the lamp list, RX_VK_RT_LIGHTS) says so: the callers ask wanted(), one load.
#include "vk_rt_emitters.h"

#include <cstdlib>
#include <cstring>
#include <mutex>

#include "vk_rt_emit.h"
#include "vk_shader.h"
#include "vk_texture.h"

namespace mkwvk::rt::emitters {
namespace {

struct State {
    std::mutex mu;
    rt_emitters::List list;
    rt_emitters::Stats stats;
    std::vector<std::pair<uint64_t, uint64_t>> by_program;   // (bulb draws seen since the last status line, by program)
    uint64_t frame = ~0ull, frames = 0;                       // (the frame of the last hook call; frames seen since the last status line)
    uint64_t last_camera_frame = 0;
    float last_eye[3]{};
    uint32_t told_new = 0, lamped = 0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: draws may come while the process leaves)
    return s;
}

/// The status line, every kLogEvery frames with a hook call: the bulb draws by program, the lights made, merged, dropped by reason, held, the brightest
void tell(State& S, uint64_t frame) {
    const rt_emitters::Stats& n = S.stats;
    char line[1100];
    int at = std::snprintf(line, sizeof line, "vk: rt emitters: frame %llu: %llu unlit blended draws and %llu glowing lit draws looked at; draws by program:",
                           static_cast<unsigned long long>(frame), static_cast<unsigned long long>(n.draws), static_cast<unsigned long long>(n.pane_draws));
    for (const auto& kv : S.by_program)
        if (at > 0 && static_cast<size_t>(at) < sizeof line)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %016llx x%llu", static_cast<unsigned long long>(kv.first),
                                static_cast<unsigned long long>(kv.second));
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; %llu new lights, %llu merged, %llu dropped (switched off); not made:", static_cast<unsigned long long>(n.created),
                            static_cast<unsigned long long>(n.merged), static_cast<unsigned long long>(n.dropped));
    for (uint32_t v = 1; v < rt_emitters::kVerdicts && at > 0 && static_cast<size_t>(at) < sizeof line; v++)
        if (n.verdicts[v] && v != rt_emitters::kNotBulb)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %llu", rt_emitters::verdict_name(v), static_cast<unsigned long long>(n.verdicts[v]));
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; %zu lights held (cap %u; %llu aged out, %llu let go with an area), %u of them have a game lamp",
                            S.list.size(), rt_emitters::kCap, static_cast<unsigned long long>(n.aged), static_cast<unsigned long long>(n.cleared), S.lamped);
    if (const rt_emitters::Emitter* b = S.list.brightest(); b && at > 0 && static_cast<size_t>(at) < sizeof line)
        std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; brightest colour %.4g %.4g %.4g at %.2f %.2f %.2f radius %.3f range %.2f (program %016llx)",
                      static_cast<double>(b->colour[0]), static_cast<double>(b->colour[1]), static_cast<double>(b->colour[2]), static_cast<double>(b->place[0]),
                      static_cast<double>(b->place[1]), static_cast<double>(b->place[2]), static_cast<double>(b->radius), static_cast<double>(b->range),
                      static_cast<unsigned long long>(b->program));
    logf("%s", line);
    S.stats = {};
    S.by_program.clear();
}

/// A new frame: old lights go (with RX_VK_RT_EMITTER_KEEP), the status line comes (S.mu held)
void frame_begin(State& S, uint64_t frame) {
    if (frame == S.frame) return;
    S.frame = frame;
    S.stats.aged += S.list.age(frame, tuning().keep);
    if (++S.frames >= rt_emitters::kLogEvery) S.frames = 0, tell(S, frame);
}

void count_program(State& S, uint64_t key) {
    for (auto& kv : S.by_program)
        if (kv.first == key) return void(kv.second++);
    if (S.by_program.size() < 8) S.by_program.emplace_back(key, 1);
}

}  // namespace

const rt_emitters::Tuning& tuning() {
    static const rt_emitters::Tuning t = rt_emitters::tuning_from(lights_on(), getenv("RX_VK_RT_EMITTERS"), getenv("RX_VK_RT_EMITTER_GAIN"), getenv("RX_VK_RT_EMITTER_CUTOFF"),
                                                                  getenv("RX_VK_RT_EMITTER_RANGE"), getenv("RX_VK_RT_EMITTER_KEEP"), getenv("RX_VK_RT_EMITTER_MAX"),
                                                                  getenv("RX_VK_RT_BULB_RADIUS"), getenv("RX_VK_RT_PANE_SHARE"), getenv("RX_VK_RT_PANES"));
    return t;
}

namespace {

/// A light made (S.mu held): into the list, told when it is one of the first kLogNew new ones
void keep_light(State& S, uint64_t frame, const rt_emitters::Emitter& e, const char* what, const char* detail) {
    bool is_new = false;
    if (const rt_emitters::Verdict r = S.list.note(frame, e, S.stats, &is_new); r != rt_emitters::kTaken) return void(S.stats.verdicts[r]++);
    if (!is_new || S.told_new >= rt_emitters::kLogNew) return;
    S.told_new++;
    logf("vk: rt emitters: new light %u (%s of program %016llx) at %.2f %.2f %.2f: drawn colour %.4g %.4g %.4g, light colour %.4g %.4g %.4g, radius %.3f m, range %.2f m; %s",
         S.told_new, what, static_cast<unsigned long long>(e.program), static_cast<double>(e.place[0]), static_cast<double>(e.place[1]), static_cast<double>(e.place[2]),
         static_cast<double>(e.shown[0]), static_cast<double>(e.shown[1]), static_cast<double>(e.shown[2]), static_cast<double>(e.colour[0]), static_cast<double>(e.colour[1]),
         static_cast<double>(e.colour[2]), static_cast<double>(e.radius), static_cast<double>(e.range), detail);
}

/// An unlit blended draw: a bulb, or not
void bulb_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v) {
    emit::Unlit u;
    if (!emit::unlit_of(s, p, u)) return;   // (a lit program, or one with a texture: the cheap tests are there)
    State& S = st();
    const uint64_t frame = texture_frame_no();
    rt_emitters::BulbDraw b;
    std::memcpy(b.rgb, u.rgb, sizeof b.rgb);
    b.alpha = u.alpha, b.exact = u.exact, b.alpha_exact = u.alpha_exact, b.blended = u.blended, b.src = u.src, b.dst = u.dst;
    b.tris = d.count > 0 ? static_cast<uint32_t>(d.count / 3) : 0;
    const emit::Bounds bounds = emit::bounds_of(s, d, false);   // (the bulb's own vertex stage adds no origin)
    if (bounds.ok) {
        b.placed = true, b.radius = bounds.radius;
        for (int r = 0; r < 3; r++)
            b.centre[r] = bounds.m[4 * r] * bounds.centre[0] + bounds.m[4 * r + 1] * bounds.centre[1] + bounds.m[4 * r + 2] * bounds.centre[2] + bounds.m[4 * r + 3];
        b.radius *= std::max({std::sqrt(bounds.m[0] * bounds.m[0] + bounds.m[1] * bounds.m[1] + bounds.m[2] * bounds.m[2]),
                              std::sqrt(bounds.m[4] * bounds.m[4] + bounds.m[5] * bounds.m[5] + bounds.m[6] * bounds.m[6]),
                              std::sqrt(bounds.m[8] * bounds.m[8] + bounds.m[9] * bounds.m[9] + bounds.m[10] * bounds.m[10])});
    }
    std::lock_guard lk(S.mu);
    frame_begin(S, frame);
    S.stats.draws++;
    count_program(S, p.key);
    rt_emitters::Emitter e;
    const rt_emitters::Verdict verdict = rt_emitters::make_bulb(b, tuning(), v.valid ? v.eye : nullptr, p.key, e);
    if (verdict == rt_emitters::kDim) S.stats.dropped += S.list.drop(e.key) ? 1 : 0;   // (the time of day turned it out)
    if (verdict != rt_emitters::kTaken) return void(S.stats.verdicts[verdict]++);
    char detail[200];
    std::snprintf(detail, sizeof detail, "alpha %.3g (blend src %d dst %d), the block's words 16-18 (not added) %g %g %g", static_cast<double>(b.alpha), b.src, b.dst,
                  static_cast<double>(bounds.origin[0]), static_cast<double>(bounds.origin[1]), static_cast<double>(bounds.origin[2]));
    keep_light(S, frame, e, "a bulb", detail);
}

/// A lit draw that glows by its own words with nothing per pixel: a pane or a closed glowing object
void pane_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v) {
    emit::Lit lit;
    const emit::LitAnswer answer = emit::lit_of(s, p, lit);
    if (answer == emit::LitAnswer::kNo) return;
    State& S = st();
    const uint64_t frame = texture_frame_no();
    if (answer == emit::LitAnswer::kPending) {
        std::lock_guard lk(S.mu);
        frame_begin(S, frame);
        S.stats.verdicts[rt_emitters::kPending]++;
        return;
    }
    std::vector<float> world;
    const bool ok = emit::triangles_of(s, d, true, rt_emitters::kPaneTrisMax, world);   // (the lit programs' vertex stages add the block's origin)
    rt_emitters::PaneDraw pd;
    std::memcpy(pd.rgb, lit.rgb, sizeof pd.rgb);
    pd.surface.ccw = s.poly.front == NVN_FRONT_FACE_CCW;
    for (size_t i = 0; ok && i + 9 <= world.size(); i += 9) pd.surface.add(&world[i], &world[i + 3], &world[i + 6]);
    pd.surface.finish();
    std::lock_guard lk(S.mu);
    frame_begin(S, frame);
    S.stats.pane_draws++;
    count_program(S, p.key);
    if (!ok) return void(S.stats.verdicts[rt_emitters::kNoPlace]++);
    rt_emitters::Emitter e;
    const rt_emitters::Verdict verdict = rt_emitters::make_pane(pd, tuning(), v.valid ? v.eye : nullptr, p.key, e);
    if (verdict == rt_emitters::kDim) S.stats.dropped += S.list.drop(e.key) ? 1 : 0;   // (the draw words turned it off: by day)
    if (verdict != rt_emitters::kTaken) return void(S.stats.verdicts[verdict]++);
    char detail[240];
    std::snprintf(detail, sizeof detail, "area %.2f m2, %s, normal %.2f %.2f %.2f (|sum|/area %.2f), %u triangles, colour %s", static_cast<double>(e.area), e.flat ? "a pane" : "closed",
                  static_cast<double>(e.normal[0]), static_cast<double>(e.normal[1]), static_cast<double>(e.normal[2]),
                  static_cast<double>(std::sqrt(pd.surface.sum[0] * pd.surface.sum[0] + pd.surface.sum[1] * pd.surface.sum[1] + pd.surface.sum[2] * pd.surface.sum[2]) / pd.surface.area),
                  pd.surface.tris, lit.exact ? "exact" : "texture taken as 1");
    keep_light(S, frame, e, e.flat ? "a pane" : "a glowing object", detail);
}

}  // namespace

void draw(const NvnState& s, const Program& p, const DrawArgs& d) {
    const View& v = view();
    if (s.color.blend_en & 1) {   // (a bulb is blended into the scene: unlit, a colour of draw words alone)
        bulb_draw(s, p, d, v);
        if (!tuning().panes) return;
    }
    if (tuning().panes) pane_draw(s, p, d, v);
}

void camera(const float eye[3], uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.last_camera_frame && rt_emitters::area_changed(eye, S.last_eye, frame, S.last_camera_frame)) {
        const uint32_t gone = S.list.clear();
        S.stats.cleared += gone;
        S.told_new = 0;
        if (gone) logf("vk: rt emitters: another area (the camera moved, or the scene was away): %u lights let go", gone);
    }
    S.last_camera_frame = frame;
    std::memcpy(S.last_eye, eye, sizeof S.last_eye);
}

void pick(const float eye[3], uint32_t slots, const std::vector<rt_lights::Lamp>& lamps, std::vector<rt_lights::GpuLight>& out) {
    State& S = st();
    std::vector<rt_emitters::Emitter> chosen;
    {
        std::lock_guard lk(S.mu);
        S.list.pick(eye, slots, lamps, chosen, &S.lamped);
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
