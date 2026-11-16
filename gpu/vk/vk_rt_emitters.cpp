// Emitter lights (vk_rt_emitters.h, rt_emitters_policy.h): the hooks read the game's state and tell the policy's rules about it. draw (a draw into the
// scene's colour) finds the lanterns' bulbs, camera (the scene's camera each frame) says when another area is loaded, pick (the passes' list) hands out the
// lights. Nothing here runs unless RX_VK_RT_EMITTERS (on with the lamp list, RX_VK_RT_LIGHTS) says so: the callers ask wanted(), one load.
#include "vk_rt_emitters.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "rt_emit_islands.h"
#include "rt_emitter_gain.h"
#include "rt_emitters_report.h"
#include "rt_light_grid.h"
#include "vk_menu.h"   // (opts.rt_emitter_gain: the Ray tracing: lantern light row)
#include "vk_rt_emit.h"
#include "vk_shader.h"
#include "vk_texture.h"

namespace mkwvk::rt::emitters {
namespace {

/// The grid's switches (RX_VK_RT_GRID_CELL, _PER_CELL, _LIGHTS, RX_VK_RT_LIGHT_FADE), read once
const rt_grid::Params& grid_params() {
    static const rt_grid::Params p = rt_grid::params_from(getenv("RX_VK_RT_GRID_CELL"), getenv("RX_VK_RT_GRID_PER_CELL"), getenv("RX_VK_RT_GRID_LIGHTS"), getenv("RX_VK_RT_LIGHT_FADE"));
    return p;
}

struct State {
    State() { list.cap = grid_params().capacity; }
    std::mutex mu;
    rt_emitters::List list;
    rt_grid::Book book{grid_params()};   // (the lights the grid holds, with their fades)
    uint64_t grid_frame = ~0ull;          // (the frame the book was last updated for: the passes ask more than once a frame)
    std::chrono::steady_clock::time_point grid_time{};
    rt_emitters::Stats stats;
    std::vector<std::pair<uint64_t, uint64_t>> by_program;   // (bulb draws seen since the last status line, by program)
    uint64_t frame = ~0ull, frames = 0;                       // (the frame of the last hook call; frames seen since the last status line)
    uint64_t last_camera_frame = 0;
    float last_eye[3]{};
    uint32_t told_new = 0, lamped = 0;
    rt_emitters::ProgramTable table;   // (the programs looked at since the last status line, and what came of their draws)
    std::unordered_map<uint64_t, std::vector<rt_emitters::PaneDraw>> islands;   // (a draw's islands by its geometry's key: the triangles of a static draw are read once)
    rt_emitters::Rank last_rank;       // (what the last grid update did: in the grid, with a game lamp, merged)
    uint64_t cache_hits = 0, cache_misses = 0, cache_ns = 0;   // (the islands' cache since the last status line: the misses cost their time)
};
std::atomic<uint32_t>& list_every() {   // (RX_VK_RT_EMITTER_LIST, or the control file's `list=`: every n-th frame the full list is told; 0 never)
    static std::atomic<uint32_t> n{rt_emitters::list_every_from(getenv("RX_VK_RT_EMITTER_LIST"))};
    return n;
}
State& st() {
    static State& s = *new State;   // (never destroyed: draws may come while the process leaves)
    return s;
}

/// The status line, every kLogEvery frames with a hook call: the bulb draws by program, the lights made, merged, dropped by reason, held, the brightest
void tell(State& S, uint64_t frame) {
    const rt_emitters::Stats& n = S.stats;
    char line[1500];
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
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; windows (view-dependent panes, lit head-on): %llu shapes made a light (%llu new), %u held; windows not made:",
                            static_cast<unsigned long long>(n.window_shapes), static_cast<unsigned long long>(n.window_new), S.list.count_kind(rt_emitters::kWindow));
    bool window_none = true;
    for (uint32_t v = 1; v < rt_emitters::kVerdicts && at > 0 && static_cast<size_t>(at) < sizeof line; v++)
        if (n.window_refused[v]) {
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %llu", rt_emitters::verdict_name(v), static_cast<unsigned long long>(n.window_refused[v]));
            window_none = false;
        }
    if (window_none && at > 0 && static_cast<size_t>(at) < sizeof line) at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " none");
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; %zu lights held (cap %u; %llu aged out, %llu let go with an area), %u of them have a game lamp",
                            S.list.size(), grid_params().capacity, static_cast<unsigned long long>(n.aged), static_cast<unsigned long long>(n.cleared), S.lamped);
    if (const rt_emitters::Emitter* b = S.list.brightest(); b && at > 0 && static_cast<size_t>(at) < sizeof line)
        std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; brightest colour %.4g %.4g %.4g at %.2f %.2f %.2f radius %.3f range %.2f (program %016llx)",
                      static_cast<double>(b->colour[0]), static_cast<double>(b->colour[1]), static_cast<double>(b->colour[2]), static_cast<double>(b->place[0]),
                      static_cast<double>(b->place[1]), static_cast<double>(b->place[2]), static_cast<double>(b->radius), static_cast<double>(b->range),
                      static_cast<unsigned long long>(b->program));
    logf("%s", line);
    const rt_emitters::Rank& r = S.last_rank;
    const rt_grid::Stats& g = S.book.grid().stats;
    const rt_grid::BookStats b = S.book.take_stats();
    logf("vk: rt emitters: the light grid: %zu lights held, %u in the grid (%u with a game lamp of their own and %u merged are not; %u fading, %u over the capacity %u), %u cells of %.1f m used, the most "
         "lights in one cell %u (a cell holds %u), %u cells overflowed and dropped %u entries, table %u buckets (load %.2f, up to %u probes), %u indices, buffer %.2f MB; %u rebuilds since the last line, "
         "%.3f ms in all (the last %.3f ms)",
         S.list.size(), g.lights, r.lamped, r.merged, b.fading, S.book.over_capacity(), grid_params().capacity, g.cells, static_cast<double>(grid_params().cell), g.most, grid_params().per_cell, g.overflowed,
         g.dropped, g.table, g.table ? static_cast<double>(g.cells) / static_cast<double>(g.table) : 0.0, g.probes, g.indices, static_cast<double>(g.bytes) / 1048576.0, b.rebuilds, b.rebuild_ms, b.last_ms);
    logf("vk: rt emitters: islands: %llu draws' shapes taken from the cache, %llu made (%.2f ms in all, the vertices read once)", static_cast<unsigned long long>(S.cache_hits),
         static_cast<unsigned long long>(S.cache_misses), static_cast<double>(S.cache_ns) / 1.0e6);
    S.cache_hits = S.cache_misses = S.cache_ns = 0;
    for (const rt_emitters::ProgramRow& row : S.table.rows()) logf("%s", rt_emitters::format_program(row).c_str());
    if (S.table.dropped()) logf("vk: rt emitters: %llu draws of programs beyond the table's %zu rows not listed", static_cast<unsigned long long>(S.table.dropped()), rt_emitters::ProgramTable::kRows);
    S.stats = {};
    S.by_program.clear();
    S.table.clear();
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
    // (its gain is not the lights': they are made at 1 and pick applies the Ray tracing: lantern light row's, so a change needs no relight; it is the row's start, start_gain)
    static const rt_emitters::Tuning t = rt_emitters::tuning_from(lights_on(), getenv("RX_VK_RT_EMITTERS"), getenv("RX_VK_RT_EMITTER_GAIN"), getenv("RX_VK_RT_EMITTER_CUTOFF"),
                                                            getenv("RX_VK_RT_EMITTER_RANGE"), getenv("RX_VK_RT_EMITTER_KEEP"), getenv("RX_VK_RT_EMITTER_MAX"),
                                                            getenv("RX_VK_RT_BULB_RADIUS"), getenv("RX_VK_RT_PANE_SHARE"), getenv("RX_VK_RT_PANES"), getenv("RX_VK_RT_GLOW"), getenv("RX_VK_RT_ISLAND_GAP"));
    return t;
}

float start_gain() { return tuning().gain; }

namespace {

/// A light made (S.mu held): into the list, counted for its program, told when it is one of the first kLogNew new ones
void keep_light(State& S, uint64_t frame, const rt_emitters::Emitter& e, const char* what, const char* detail) {
    bool is_new = false;
    const uint64_t merged_before = S.stats.merged;
    const rt_emitters::Verdict r = S.list.note(frame, e, S.stats, &is_new);
    S.table.add(e.program, e.kind == rt_emitters::kBulb ? "bulb" : e.kind == rt_emitters::kWindow ? "window" : "glow", r, is_new, S.stats.merged != merged_before);
    if (r != rt_emitters::kTaken) return void(S.stats.verdicts[r]++);
    if (is_new && e.kind == rt_emitters::kWindow) S.stats.window_new++;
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
    if (verdict != rt_emitters::kTaken) return S.table.add(p.key, "bulb", verdict), void(S.stats.verdicts[verdict]++);
    char detail[200];
    std::snprintf(detail, sizeof detail, "alpha %.3g (blend src %d dst %d), the block's words 16-18 (not added) %g %g %g", static_cast<double>(b.alpha), b.src, b.dst,
                  static_cast<double>(bounds.origin[0]), static_cast<double>(bounds.origin[1]), static_cast<double>(bounds.origin[2]));
    keep_light(S, frame, e, "a bulb", detail);
}

/// A lit draw that glows by its own words with nothing per pixel: a pane, or a closed glowing object (a lantern's glass)
void pane_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v) {
    emit::Lit lit;
    const uint32_t accept = tuning().glow;
    // (#727's glow family first, by its c5 words as emission_note reads them; then the emission analysis' classes)
    emit::LitAnswer answer = (accept & emit::kGlowFamily) && emit::glow_family_of(s, p, d, lit) ? emit::LitAnswer::kYes : emit::LitAnswer::kNo;
    if (answer == emit::LitAnswer::kNo && (accept & ~static_cast<uint32_t>(emit::kGlowFamily))) answer = emit::lit_of(s, p, lit, accept & ~static_cast<uint32_t>(emit::kGlowFamily));
    if (answer == emit::LitAnswer::kNo) return;
    State& S = st();
    const uint64_t frame = texture_frame_no();
    if (answer == emit::LitAnswer::kPending) {
        std::lock_guard lk(S.mu);
        frame_begin(S, frame);
        S.stats.verdicts[rt_emitters::kPending]++;
        S.table.add(p.key, "glow", rt_emitters::kPending);
        return;
    }
    // (the draw's shapes: islands of connected triangles, those that touch grouped; kept by the draw's geometry key, so a static draw's vertices are read once, not every frame)
    const uint64_t geometry = emit::geometry_key(s, d);
    std::vector<rt_emitters::PaneDraw> built;
    bool miss = false;
    if (geometry) {
        {
            std::lock_guard lk(S.mu);
            miss = S.islands.find(geometry) == S.islands.end();
        }
        if (miss) {
            const int64_t t0 = prof_now();
            std::vector<float> world;
            if (emit::triangles_of(s, d, true, rt_emitters::kDrawTrisMax, world)) built = rt_emitters::island_shapes(world, s.poly.front == NVN_FRONT_FACE_CCW, tuning().island_gap);
            const int64_t dt = prof_now() - t0;
            std::lock_guard lk(S.mu);
            if (S.islands.size() >= 512) S.islands.clear();
            S.islands[geometry] = built;   // (an empty list too: a draw that is not read is not read again)
            S.cache_misses++, S.cache_ns += static_cast<uint64_t>(dt > 0 ? dt : 0);
        }
    }
    std::lock_guard lk(S.mu);
    frame_begin(S, frame);
    S.stats.pane_draws++;
    count_program(S, p.key);
    if (!miss) S.cache_hits++;
    const auto found = geometry ? S.islands.find(geometry) : S.islands.end();
    const bool window = std::strcmp(lit.dep, "view") == 0;   // (the program's colour depends on the view: lit at its head-on value, a window where the shape is flat)
    if (found == S.islands.end() || found->second.empty()) {
        if (window) S.stats.window_refused[rt_emitters::kNoPlace]++;
        return S.table.add(p.key, window ? "window" : "glow", rt_emitters::kNoPlace), void(S.stats.verdicts[rt_emitters::kNoPlace]++);
    }
    const std::vector<rt_emitters::PaneDraw>& shapes = found->second;
    for (const rt_emitters::PaneDraw& shape : shapes) {
        rt_emitters::PaneDraw pd = shape;
        std::memcpy(pd.rgb, lit.rgb, sizeof pd.rgb);
        pd.textured = lit.assumed_textures > 0, pd.view = window;
        rt_emitters::Emitter e;
        const rt_emitters::Verdict verdict = rt_emitters::make_pane(pd, tuning(), v.valid ? v.eye : nullptr, p.key, e);
        if (verdict == rt_emitters::kDim) S.stats.dropped += S.list.drop(e.key) ? 1 : 0;   // (the draw words turned it off: by day)
        if (window) {   // (the counts of the status line: a view-dependent program's shapes that became windows, and why the others did not)
            if (verdict != rt_emitters::kTaken) S.stats.window_refused[verdict]++;
            else if (e.kind == rt_emitters::kWindow) S.stats.window_shapes++;
        }
        if (verdict != rt_emitters::kTaken) {
            S.table.add(p.key, window ? "window" : "glow", verdict), S.stats.verdicts[verdict]++;
            if (verdict >= rt_emitters::kShapeArea) {   // (the numbers of the first shape refused for a program: which rule, and how near)
                char text[200];
                const float nl = std::sqrt(pd.surface.sum[0] * pd.surface.sum[0] + pd.surface.sum[1] * pd.surface.sum[1] + pd.surface.sum[2] * pd.surface.sum[2]);
                std::snprintf(text, sizeof text, "area %.4f m2, bounds radius %.3f m, %u triangles, |sum|/area %.2f, %u islands, at %.2f %.2f %.2f", static_cast<double>(pd.surface.area),
                              static_cast<double>(pd.bound_radius), pd.surface.tris, static_cast<double>(pd.surface.area > 0 ? nl / pd.surface.area : 0.0f), pd.pieces,
                              static_cast<double>(pd.bound_centre[0]), static_cast<double>(pd.bound_centre[1]), static_cast<double>(pd.bound_centre[2]));
                S.table.example(p.key, verdict, text);
            }
            continue;
        }
        e.groups = static_cast<uint32_t>(shapes.size());
        char detail[300];
        std::snprintf(detail, sizeof detail, "area %.2f m2, bounds radius %.3f m, %s, normal %.2f %.2f %.2f (|sum|/area %.2f), %u triangles of %u islands in %zu shapes, class %s/%s, colour %s",
                      static_cast<double>(e.area), static_cast<double>(pd.bound_radius), e.kind == rt_emitters::kGlass ? "a glass" : e.flat ? "a pane" : "closed", static_cast<double>(e.normal[0]),
                      static_cast<double>(e.normal[1]), static_cast<double>(e.normal[2]),
                      static_cast<double>(std::sqrt(pd.surface.sum[0] * pd.surface.sum[0] + pd.surface.sum[1] * pd.surface.sum[1] + pd.surface.sum[2] * pd.surface.sum[2]) / pd.surface.area),
                      pd.surface.tris, pd.pieces, shapes.size(), lit.cls, lit.dep, lit.exact ? "exact" : "texture taken as 1");
        keep_light(S, frame, e, e.kind == rt_emitters::kGlass ? "a glass" : e.flat ? "a pane" : "a glowing object", detail);
    }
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
        S.islands.clear();
        const uint32_t gone = S.list.clear();
        S.stats.cleared += gone;
        S.told_new = 0;
        if (gone) logf("vk: rt emitters: another area (the camera moved, or the scene was away): %u lights let go", gone);
    }
    S.last_camera_frame = frame;
    std::memcpy(S.last_eye, eye, sizeof S.last_eye);
}

void grid_frame(const std::vector<rt_lights::Lamp>& lamps, GridFrame& io) {
    State& S = st();
    if (gain_changed(opts.rt_emitter_gain)) logf("vk: rt emitters: gain now %s", gain_text(opts.rt_emitter_gain));
    const uint64_t frame = texture_frame_no();
    std::vector<rt_emitters::Row> rows;
    bool due = false;
    {
        std::lock_guard lk(S.mu);
        if (S.grid_frame != frame) {   // (once a frame: the fades move by the time between frames, and the passes ask more than once)
            const auto now = std::chrono::steady_clock::now();
            const double dt = S.grid_frame == ~0ull ? 0.0 : std::min(std::chrono::duration<double>(now - S.grid_time).count(), 0.25);
            S.grid_frame = frame, S.grid_time = now;
            std::vector<rt_emitters::Emitter> eligible;
            S.list.eligible(lamps, eligible, &S.last_rank);
            S.lamped = S.last_rank.lamped;
            S.book.update(eligible, gain_of(opts.rt_emitter_gain), dt);
            due = rt_emitters::list_due(list_every().load(), frame);
            if (due) S.list.rank(lamps, rows);
        }
        const rt_grid::Built& g = S.book.grid();
        io.lights_changed = io.lights_version != S.book.lights_version(), io.grid_changed = io.grid_version != S.book.grid_version();
        io.lights_version = S.book.lights_version(), io.grid_version = S.book.grid_version();
        io.capacity = grid_params().capacity;
        if (io.grid_changed) io.head.assign(g.head, g.head + rt_grid::kHeadWords), io.table = g.table, io.indices = g.indices;
        if (io.lights_changed) io.lights = S.book.lights();
        io.count = S.book.count();
    }
    if (!due) return;
    logf("%s", rt_emitters::format_list_head(frame, rows.size(), S.last_rank).c_str());
    uint32_t i = 0;
    for (const rt_emitters::Row& r : rows) logf("%s", rt_emitters::format_light(i++, r).c_str());
}

uint64_t grid_bytes() { return rt_grid::buffer_bytes(grid_params()); }

void set_list_every(uint32_t frames) { list_every().store(frames); }

uint32_t held() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return static_cast<uint32_t>(S.list.size());
}

uint32_t in_grid() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.book.count();
}

}   // namespace mkwvk::rt::emitters
