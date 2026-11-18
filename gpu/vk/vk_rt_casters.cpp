// (see vk_rt_casters.h)
#include "vk_rt_casters.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

#include "vk_internal.h"
#include "vk_rt_cloth.h"
#include "vk_rt_glass.h"

namespace mkwvk::rt::casters {
namespace {

struct Row {
    Item item;
    int8_t source = -2;   // (-2: nothing kept; -1: the camera's)
    uint64_t seen = 0;
    bool mesh = false;
    bool captured = false;   // (a swaying-cloth draw taken by transform feedback)
    int captured_cut = 0;    // (ours, not #727's: its note: 0 solid (no cut-out), 1 a cut-out with its baked bits, 2 a cut-out without bits, 3 kept from its last capture: not drawn this frame)
    uint8_t real = kept::kShadowOnly;   // (rt_kept_policy.h Real)
    uint64_t frame = 0;                 // (the present it was placed at: a fresh row is of this frame only)
};
/// A row made field by field: a positional initializer of Row put the swaying-cloth flag before `real` once, `real` took the present's number (a byte that indexed the report's arrays past their end: a crash in report_kept)
Row make_row(const Item& item, int source, uint64_t seen, bool mesh, uint8_t real, uint64_t frame) {
    Row r;
    r.item = item, r.source = static_cast<int8_t>(source), r.seen = seen, r.mesh = mesh, r.real = real < kept::kReals ? real : static_cast<uint8_t>(kept::kShadowOnly), r.frame = frame;
    return r;
}
struct State {
    std::mutex mu;
    bool collect = false;
    kept::Live live;
    std::string last_ctl;
    int keepall_pending = -1;
    uint64_t presents = 0;
    std::vector<Row> rows;
    Index camera, last_camera;
    // (the collecting frame's casters, resolved against the frame's camera instances at its end)
    struct Caster {
        Source source;
        Item item;
        bool keyed;
    };
    std::vector<Caster> casters;
    Tally total;
    uint64_t camera_mesh_n = 0, camera_mesh_tris = 0;
};
State& st() {
    static State& s = *new State;
    return s;
}
std::atomic<bool> g_status{false};
bool census_env() {
    static const bool on = env_on("RX_VK_RT_CASTER_CENSUS");
    return on;
}

void set_row(State& S, uint32_t row, const Row& r) {
    if (row >= (1u << 22)) return;
    if (row >= S.rows.size()) S.rows.resize(row + 1);
    S.rows[row] = r;
}

void report(State& S) {
    const Tally& t = S.total;
    if (!t.frames && !t.statics.frames) return;
    const double f = static_cast<double>(t.frames);
    logf("vk: rt casters: census of %llu frames (a frame every 600 has every kept caster looked at); the camera's instances in a frame: %.0f with an object block or a matrix, %.0f triangles; mesh draws of the "
         "camera: %.1f instances, %.0f triangles a frame",
         static_cast<unsigned long long>(t.frames), static_cast<double>(t.camera_instances) / f, static_cast<double>(t.camera_tris) / f, static_cast<double>(S.camera_mesh_n) / f,
         static_cast<double>(S.camera_mesh_tris) / f);
    for (int s = 0; s < kSources; s++) {
        uint64_t n = 0, tr = 0;
        for (int sh = 0; sh < kShares; sh++) n += t.n[s][sh], tr += t.tris[s][sh];
        if (!n) continue;
        logf("vk: rt casters:   %s: %.1f instances a frame (%.0f triangles), of them %.1f taken by the sun's mask 0x9f (mask 0x80) and %.1f blockers (0x40 alone: the geometry the camera never drew), %.1f with the identity matrix;",
             source_name(static_cast<uint8_t>(s)), static_cast<double>(n) / f, static_cast<double>(tr) / f, static_cast<double>(t.caster_n[s]) / f, static_cast<double>(t.blocker_n[s]) / f,
             static_cast<double>(t.identity_n[s]) / f);
        for (int sh = 0; sh < kShares; sh++)
            logf("vk: rt casters:       a camera instance shares %s: %.1f instances (%.0f triangles) a frame", share_name(static_cast<uint8_t>(sh)), static_cast<double>(t.n[s][sh]) / f,
                 static_cast<double>(t.tris[s][sh]) / f);
    }
    const StaticSplit& x = t.statics;
    if (x.frames) {
        const double g = static_cast<double>(x.frames);
        uint64_t all = 0;
        for (int k = 0; k < kStaticKinds; k++) all += x.n[k];
        logf("vk: rt casters: the static shadow map's casters (kept for the area, placed or not): %.0f, of them", static_cast<double>(all) / g);
        for (int k = 0; k < kStaticKinds; k++)
            logf("vk: rt casters:   %s: %.0f (%.0f triangles), %.0f with a material slot, %.0f with a cut-out's records", static_kind_name(static_cast<uint8_t>(k)), static_cast<double>(x.n[k]) / g,
                 static_cast<double>(x.tris[k]) / g, static_cast<double>(x.with_material[k]) / g, static_cast<double>(x.with_cut[k]) / g);
        logf("vk: rt casters:   the camera's static models (the remembered set): %.0f; %.0f of them are not in the static shadow map at their place, %.0f have a geometry that is not in it at all",
             static_cast<double>(x.camera_models) / g, static_cast<double>(x.camera_missing_place) / g, static_cast<double>(x.camera_missing_geometry) / g);
    }
    S.total = Tally{};
    S.camera_mesh_n = S.camera_mesh_tris = 0;
}

}  // namespace

bool on() { return census_env(); }
bool wanted() { return census_env() || glass::probing() || g_status.load(std::memory_order_relaxed); }
void set_status(bool path_mode) { g_status.store(path_mode, std::memory_order_relaxed); }

int keptswap_word() { return st().live.keptswap; }
int keptgone_word() { return st().live.keptgone; }
int cloth_word() { return st().live.cloth; }
int clothscan_word() { return st().live.clothscan; }
int warpfree_word() { return st().live.warpfree; }
int clothkeep_word() { return st().live.clothkeep; }
int jumpclear_word() { return st().live.jumpclear; }
int idlekeep_word() { return st().live.idlekeep; }
int vramline_word() { return st().live.vramline; }
int glassintake_word() { return st().live.glassintake; }
int budgetkeep_word() { return st().live.budgetkeep; }
int hulls_word() { return st().live.hulls; }
int clothkey_word() { return st().live.clothkey; }
int roomrule_word() { return st().live.roomrule; }
int blascompact_word() { return st().live.blascompact; }
int cascut_word() { return st().live.cascut; }
int preupgrade_word() { return st().live.preupgrade; }   // (read without the lock: an int written by poll once a frame)
bool keptclass() { return st().live.keptclass; }   // (read without the lock: a bool written by poll once a frame)

bool poll(uint64_t presents) {
    State& S = st();
    std::lock_guard lk(S.mu);
    static const bool first = [&] {
        const char* e = getenv("RX_VK_RT_KEPTCLASS");
        S.live.keptclass = e && *e ? atoi(e) != 0 : true;   // (default ON since the pond of 2026-11-18: with it off a kept model carries the caster class 0x80, which the reflection rays (mask 0x17) do not take, so the models the mirror sees and the camera does not drew in and out; keptclass=0 or RX_VK_RT_KEPTCLASS=0 turns it off)
        return true;
    }();
    (void)first;
    S.presents = presents;
    if (presents % 30 != 0) return false;
    static const char* const path = getenv("RX_VK_RT_PT_CTL");
    if (!path || !*path) return false;
    char text[1024]{};
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    const std::string now(text, n);
    if (now == S.last_ctl) return false;
    S.last_ctl = now;
    const bool before = S.live.keptclass;
    const kept::Live was = S.live;
    int keepall = -1;
    kept::apply_text(now, S.live, &keepall);
    if (!kept::same(was, S.live))   // (every word of ours is confirmed: -1 is not said; the words belong in RX_VK_RT_PT_CTL's file, not in the scene's leave.ctl)
        logf("vk: rt kept: the path mode's control file now says: keptclass=%d keepall=%d keptswap=%d keptgone=%d cloth=%d clothscan=%d clothkeep=%d warpfree=%d jumpclear=%d idlekeep=%d vramline=%d glassintake=%d preupgrade=%d budgetkeep=%d hulls=%d cascut=%d clothkey=%d roomrule=%d blascompact=%d (-1: not said, the environment's)", S.live.keptclass ? 1 : 0, S.live.keepall, S.live.keptswap,
             S.live.keptgone, S.live.cloth, S.live.clothscan, S.live.clothkeep, S.live.warpfree, S.live.jumpclear, S.live.idlekeep, S.live.vramline, S.live.glassintake, S.live.preupgrade, S.live.budgetkeep, S.live.hulls, S.live.cascut, S.live.clothkey, S.live.roomrule, S.live.blascompact);
    if (keepall >= 0) S.keepall_pending = keepall;
    if (S.live.keptclass != before) logf("vk: rt kept: keptclass is now %d (a remembered model and a static shadow map caster of the camera's geometry carry their own camera class in the path-traced mode)", S.live.keptclass ? 1 : 0);
    return S.live.keptclass != before;
}

int take_keepall() {
    State& S = st();
    std::lock_guard lk(S.mu);
    const int v = S.keepall_pending;
    S.keepall_pending = -1;
    return v;
}

bool begin(uint64_t presents) {
    if (!wanted()) return false;
    State& S = st();
    std::lock_guard lk(S.mu);
    S.camera.clear(), S.casters.clear();
    S.collect = census_env() && presents % 600 == 599;
    return S.collect;
}

void note(uint32_t row, int source, const Item& item, uint64_t seen, bool shown) {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    set_row(S, row, make_row(item, source, seen, false, kept::real_of(source, shown, source < 0), S.presents));
    if (source < 0) {
        S.camera.add(item);
        if (S.collect) S.total.camera_instances++, S.total.camera_tris += item.tris;
    } else if (S.collect) {
        S.casters.push_back({static_cast<Source>(source), item, true});
    }
}

void mark_captured(uint32_t row, int cut) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (row < S.rows.size()) S.rows[row].captured = true, S.rows[row].captured_cut = cut;
}

void note_mesh(uint32_t row, int source, uint32_t triangles, uint32_t mask, uint64_t program) {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    Item it;
    it.tris = triangles, it.mask = mask, it.program = program;
    set_row(S, row, make_row(it, source, 0, true, source < 0 ? kept::kDrawnNow : kept::kShadowOnly, S.presents));
    if (!S.collect) return;
    if (source < 0) S.camera_mesh_n++, S.camera_mesh_tris += triangles;
    else S.casters.push_back({static_cast<Source>(source), it, false});
}

void note_static(int kind, uint32_t triangles, bool material, bool cut) {
    if (!census_env() || kind < 0 || kind >= kStaticKinds) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    StaticSplit& x = S.total.statics;
    x.n[kind]++, x.tris[kind] += triangles, x.with_material[kind] += material, x.with_cut[kind] += cut;
}

void note_camera_models(uint64_t models, uint64_t missing_place, uint64_t missing_geometry) {
    if (!census_env()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    StaticSplit& x = S.total.statics;
    x.camera_models += models, x.camera_missing_place += missing_place, x.camera_missing_geometry += missing_geometry, x.frames++;
}

void report_kept(uint64_t presents, uint32_t inst_base, const std::function<bool(uint32_t)>& store_live, uint32_t preloaded, uint32_t preload_cap) {
    if (!g_status.load(std::memory_order_relaxed)) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    uint64_t n[kept::kReals] = {}, with_class = 0, tris[kept::kReals] = {};
    for (uint32_t row = 0; row < S.rows.size(); row++) {
        const Row& r = S.rows[row];
        if (r.source == -2) continue;
        if (row >= inst_base ? r.frame + 1 < presents : !store_live(row)) continue;
        const size_t k = std::min<size_t>(r.real, kept::kReals - 1);   // (a row made field by field: never past the arrays)
        n[k]++, tris[k] += r.item.tris;
        if (r.real == kept::kKept && (r.item.mask & 3u)) with_class++;
    }
    logf("vk: rt kept: instances now: %llu real and drawn now (%llu triangles), %llu real and kept (%llu triangles; %llu of them carry the camera class 0x01 or 0x02, the rest 0x80), %llu shadow-only (%llu triangles); keptclass %d; "
         "the preload set %u of its cap %u", static_cast<unsigned long long>(n[kept::kDrawnNow]), static_cast<unsigned long long>(tris[kept::kDrawnNow]), static_cast<unsigned long long>(n[kept::kKept]),
         static_cast<unsigned long long>(tris[kept::kKept]), static_cast<unsigned long long>(with_class), static_cast<unsigned long long>(n[kept::kShadowOnly]), static_cast<unsigned long long>(tris[kept::kShadowOnly]),
         S.live.keptclass ? 1 : 0, preloaded, preload_cap);
}

void end(uint64_t presents) {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.collect) {
        S.total.frames++;
        for (const State::Caster& c : S.casters) S.total.add(c.source, c.keyed ? S.camera.classify(c.item) : kNone, c.item);
        S.collect = false;
    }
    S.last_camera = std::move(S.camera);
    S.camera = Index{};
    if (census_env() && presents % 600 == 0) report(S);
}

std::string describe(uint32_t row, uint64_t now, bool brief) {
    if (!wanted()) return {};
    State& S = st();
    std::lock_guard lk(S.mu);
    if (row >= S.rows.size() || S.rows[row].source == -2) return {};
    const Row& r = S.rows[row];
    char text[900];
    int at = 0;
    const auto put = [&](const char* fmt, auto... a) { at += std::snprintf(text + at, sizeof text - static_cast<size_t>(at), fmt, a...); };
    if (r.captured) put(r.captured_cut == 3 ? "a swaying-cloth draw NOT drawn this frame: its last captured shape stands (clothkeep), with its note's cut-out bits if it had them; " : r.captured_cut == 1 ? "a swaying-cloth draw taken by transform feedback this frame, a CUT-OUT with its baked bits; " : r.captured_cut == 2 ? "a swaying-cloth draw taken by transform feedback this frame, a cut-out WITHOUT bits (whole triangles); " : "a swaying-cloth draw taken by transform feedback this frame, a SOLID note (no cut-out: whole triangles); ");
    if (r.source < 0) put("placed as the camera's draw%s", r.mesh ? " (a mesh-shader draw: no object block or matrix)" : "");
    else {
        put("placed as %s", source_name(static_cast<uint8_t>(r.source)));
        if (r.source == kRemembered && r.seen) put(", last drawn by the camera %llu frames ago", static_cast<unsigned long long>(now > r.seen ? now - r.seen : 0));
        if (r.mesh) put(" (a mesh-shader draw: no object block or matrix, one bottom level a draw)");
    }
    if (!r.mesh && !brief) {
        put("; object block %#llx, world matrix cell (%.1f %.1f %.1f)%s", static_cast<unsigned long long>(r.item.object), static_cast<double>(r.item.m[3]), static_cast<double>(r.item.m[7]),
            static_cast<double>(r.item.m[11]), identity_matrix(r.item.m) ? " (the identity: no object to tell)" : "");
        std::vector<const Item*> block, matrix;
        S.last_camera.twins(r.item, &block, &matrix);
        const auto list = [&](const char* what, const std::vector<const Item*>& v) {
            put("; camera instances sharing %s: %zu", what, v.size());
            for (size_t i = 0; i < v.size() && i < 4; i++)
                put(" [program %016llx, geometry %016llx, %u triangles, mask %#x]", static_cast<unsigned long long>(v[i]->program), static_cast<unsigned long long>(v[i]->geometry), v[i]->tris, v[i]->mask);
        };
        list("the object block", block), list("the world matrix (another geometry)", matrix);
    }
    std::string out(text, static_cast<size_t>(std::min<int>(at, sizeof text - 1)));
    if (!brief && !r.mesh && r.item.program) {   // (the cloth probe's account of the program: a camera draw taken as a static model)
        const std::string cloth = cloth::describe(r.item.program);
        if (!cloth.empty()) out += "; " + cloth;
    }
    return out;
}

}  // namespace mkwvk::rt::casters

namespace mkwvk {
namespace {
std::atomic<uint64_t> g_line_passes{0}, g_line_excess_mb{0};
}
/// (ours, not #727's) The textures' squeeze line in the path-traced mode (vk_texture.cpp, the one marked hook line): the replay's 97 % of what the driver allows on a dedicated card is 7 points past the 90 % at which the machine is watched, and the path mode holds 3 to 4 GB the textures' budget
/// does not count. vramline=<pct> (50 to 99), RX_VK_RT_VRAM_LINE (default 86; 0: the replay's line); only with RX_VK_RT on. Counted: the passes the lower line asked for, and the MB over it
uint64_t rt_vram_line_pct(uint64_t base_pct, uint64_t used, uint64_t allowed) {
    static const bool rt_on = [] {
        const char* e = getenv("RX_VK_RT");
        return e && *e && atoi(e) != 0;
    }();
    if (!rt_on) return base_pct;
    static const int env = [] {
        const char* e = getenv("RX_VK_RT_VRAM_LINE");
        const int n = e && *e ? atoi(e) : 86;
        return n <= 0 ? 0 : std::clamp(n, 50, 99);
    }();
    const int word = rt::casters::vramline_word();
    const uint64_t pct = word >= 0 ? static_cast<uint64_t>(word) : static_cast<uint64_t>(env);
    if (!pct || pct >= base_pct) return base_pct;
    const uint64_t line = allowed / 100 * pct, replay_line = allowed / 100 * base_pct;
    if (used > line && used <= replay_line) g_line_passes++, g_line_excess_mb += (used - line) >> 20;
    return pct;
}
void rt_vram_line_stats(uint64_t* passes, uint64_t* excess_mb) {
    *passes = g_line_passes.load(), *excess_mb = g_line_excess_mb.load();
}
}  // namespace mkwvk

namespace mkwvk {
namespace {
std::atomic<uint64_t> g_room_asked{0}, g_room_changed{0};
}
/// (ours, not #727's) The free space the textures' squeeze counts as room (vk_texture.cpp, one marked line): the replay waits to squeeze while VMA's blocks hold an eighth of what the driver allows free, because "new images take that space". In the path-traced mode most of that
/// free space is in our buffers' blocks (the bottom levels', the arenas'), which no texture or target image can take: the Market's close, 11,669 of 12,938 MB, 1,822 MB free in the blocks, textures 3,423 MB against a budget of 2,840: "at the driver's limit, room in the blocks: not squeezed".
/// roomrule=1 (RX_VK_RT_ROOM_RULE=1, default off) counts the image pools' free space alone. Counted: the passes asked and those where the answer changed
uint64_t rt_room_free(uint64_t block_free, uint64_t allowed) {
    static const bool rt_on = [] {
        const char* e = getenv("RX_VK_RT");
        return e && *e && atoi(e) != 0;
    }();
    static const bool env = [] {
        const char* e = getenv("RX_VK_RT_ROOM_RULE");
        return e && *e && atoi(e) != 0;
    }();
    const int word = rt::casters::roomrule_word();
    if (!rt_on || !(word >= 0 ? word != 0 : env)) return block_free;
    g_room_asked++;
    const uint64_t images = vma_image_pools_free();
    if (block_free >= allowed / 8 && images < allowed / 8) g_room_changed++;
    return std::min(block_free, images);
}
void rt_room_stats(uint64_t* asked, uint64_t* changed) {
    *asked = g_room_asked.load(), *changed = g_room_changed.load();
}
}  // namespace mkwvk
