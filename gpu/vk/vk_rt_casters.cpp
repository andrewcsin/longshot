// (see vk_rt_casters.h)
#include "vk_rt_casters.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

#include "vk_internal.h"
#include "vk_rt_glass.h"

namespace mkwvk::rt::casters {
namespace {

struct Row {
    Item item;
    int8_t source = -2;   // (-2: nothing kept; -1: the camera's)
    uint64_t seen = 0;
    bool mesh = false;
};
struct State {
    std::mutex mu;
    bool collect = false;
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
bool wanted() { return census_env() || glass::probing(); }

bool begin(uint64_t presents) {
    if (!wanted()) return false;
    State& S = st();
    std::lock_guard lk(S.mu);
    S.camera.clear(), S.casters.clear();
    S.collect = census_env() && presents % 600 == 599;
    return S.collect;
}

void note(uint32_t row, int source, const Item& item, uint64_t seen) {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    set_row(S, row, {item, static_cast<int8_t>(source), seen, false});
    if (source < 0) {
        S.camera.add(item);
        if (S.collect) S.total.camera_instances++, S.total.camera_tris += item.tris;
    } else if (S.collect) {
        S.casters.push_back({static_cast<Source>(source), item, true});
    }
}

void note_mesh(uint32_t row, int source, uint32_t triangles, uint32_t mask, uint64_t program) {
    if (!wanted()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    Item it;
    it.tris = triangles, it.mask = mask, it.program = program;
    set_row(S, row, {it, static_cast<int8_t>(source), 0, true});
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
    return std::string(text, static_cast<size_t>(std::min<int>(at, sizeof text - 1)));
}

}  // namespace mkwvk::rt::casters
