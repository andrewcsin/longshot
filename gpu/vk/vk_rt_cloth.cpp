// (see vk_rt_cloth.h)
#include "vk_rt_cloth.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "rt_cloth_scan.h"
#include "vk_internal.h"
#include "vk_shader.h"

namespace mkwvk::rt::cloth {
namespace {

struct Seen {
    Scan scan;
    bool scanned = false;
    bool told = false;
    DrawFacts last;
    uint64_t draws = 0;
    uint32_t joint_draws = 0;
};
struct Window {   // (a frame's, then the 600's sums)
    uint64_t draws[3] = {}, tris[3] = {}, joint_draws[3] = {}, joint_tris[3] = {}, unscanned = 0;
};
struct State {
    std::mutex mu;
    std::unordered_map<uint64_t, Scan> scans;          // (by key and variant: mix)
    std::unordered_map<uint64_t, Seen> by_key;         // (by key: what was seen drawn)
    Window win;
    uint64_t frames = 0;
    std::atomic<bool> cache_started{false}, cache_done{false};
    size_t scanned_total = 0;
};
State& st() {
    static State& s = *new State;
    return s;
}
uint64_t id_of(uint64_t key, uint64_t variant) { return key * 0x9e3779b97f4a7c15ull ^ (variant + 0x7f4a7c15ull + (key << 6) + (key >> 2)); }

std::string words_text(const Scan& s) {
    std::string t;
    for (const auto& [b, w] : s.words) {
        char one[40];
        std::snprintf(one, sizeof one, "%sblock %u word %u", t.empty() ? "" : ", ", b, w);
        t += one;
    }
    return t;
}
const char* pass_name(int pass) { return pass == 0 ? "the pre-pass" : pass == 1 ? "a sun cascade" : "the static shadow map"; }

void scan_cache(State& S) {
    if (S.cache_started.exchange(true)) return;
    std::thread([&S] {
        program_cache_each([&](const KeptProgram& k) {
            if (k.mesh) return;
            for (const auto& st : k.stages) {
                if (st.first != VK_SHADER_STAGE_VERTEX_BIT) continue;
                const Scan sc = scan_vertex(st.second.data(), st.second.size());
                std::lock_guard lk(S.mu);
                S.scans[id_of(k.key, k.variant)] = sc;
                S.scanned_total++;
                break;
            }
        });
        S.cache_done = true;
        logf("vk: rt cloth: the program cache's vertex stages scanned: %zu in all so far", st().scanned_total);
    }).detach();
}

}  // namespace

bool on() {
    static const bool v = env_on("RX_VK_RT_CLOTH_PROBE");
    return v;
}

void program_translated(uint64_t key, uint64_t variant, const std::vector<uint32_t>& vertex_spirv) {
    if (!on()) return;
    const Scan sc = scan_vertex(vertex_spirv.data(), vertex_spirv.size());
    State& S = st();
    std::lock_guard lk(S.mu);
    S.scans[id_of(key, variant)] = sc;
    S.scanned_total++;
}

void note_draw(const DrawFacts& d) {
    if (!on()) return;
    State& S = st();
    scan_cache(S);
    std::lock_guard lk(S.mu);
    Seen& seen = S.by_key[d.key];
    seen.last = d, seen.draws++;
    const auto sc = S.scans.find(id_of(d.key, d.variant));
    if (sc != S.scans.end()) seen.scan = sc->second, seen.scanned = true;
    const int pass = std::clamp(d.pass, 0, 2);
    if (!seen.scanned) S.win.unscanned++;
    const bool sine = seen.scanned && seen.scan.sine_to_position, joint = d.int_attr >= 0;
    if (sine) S.win.draws[pass]++, S.win.tris[pass] += d.triangles;
    if (joint) S.win.joint_draws[pass]++, S.win.joint_tris[pass] += d.triangles, seen.joint_draws++;
    if ((sine || joint) && !seen.told) {
        seen.told = true;
        static std::atomic<int> told{0};
        if (told++ < 64) {
            char head[200];
            std::snprintf(head, sizeof head, "vk: rt cloth: program %016llx (%s), %u triangles, %u attributes", static_cast<unsigned long long>(d.key), pass_name(pass), d.triangles, d.nvattr);
            std::string text = head;
            if (sine) {
                char b[260];
                std::snprintf(b, sizeof b, ": its vertex stage moves the position by a sine of a uniform-fed value (%u sine terms; %s)", seen.scan.sine_terms, words_text(seen.scan).c_str());
                text += b;
            }
            if (joint) {
                char b[260];
                std::snprintf(b, sizeof b, "%s it has an integer attribute %d (NVN format %#x), placed as a static model: the skinned test did not take it (needs 7 attributes, a joint attribute 6 and a bone block of 48-byte matrices at "
                              "block 3 or 4; here %u attributes, bone block %d)", sine ? ";" : ":", d.int_attr, d.int_fmt, d.nvattr, d.bone_block);
                text += b;
            }
            logf("%s", text.c_str());
        }
    }
}

void end_frame(uint64_t presents) {
    if (!on() || presents % 600 != 0) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    uint64_t flagged = 0, scanned = 0, joint_programs = 0;
    for (const auto& kv : S.by_key) {
        flagged += kv.second.scanned && kv.second.scan.sine_to_position;
        scanned += kv.second.scanned;
        joint_programs += kv.second.joint_draws > 0;
    }
    const double f = 600.0;
    const Window& w = S.win;
    logf("vk: rt cloth: a frame has %.1f draws (%.0f triangles) whose vertex stage moves the position by a sine of a uniform-fed value (pre-pass %.1f, cascades %.1f, static map %.1f), and %.1f draws (%.0f triangles) placed "
         "as static models that carry an integer attribute after the position (pre-pass %.1f, cascades %.1f, static map %.1f); %llu programs drawn, %llu scanned (%zu in all), %llu flagged by the sine, %llu with an "
         "integer attribute; %llu draws of programs not scanned yet%s",
         static_cast<double>(w.draws[0] + w.draws[1] + w.draws[2]) / f, static_cast<double>(w.tris[0] + w.tris[1] + w.tris[2]) / f, static_cast<double>(w.draws[0]) / f, static_cast<double>(w.draws[1]) / f,
         static_cast<double>(w.draws[2]) / f, static_cast<double>(w.joint_draws[0] + w.joint_draws[1] + w.joint_draws[2]) / f, static_cast<double>(w.joint_tris[0] + w.joint_tris[1] + w.joint_tris[2]) / f,
         static_cast<double>(w.joint_draws[0]) / f, static_cast<double>(w.joint_draws[1]) / f, static_cast<double>(w.joint_draws[2]) / f, static_cast<unsigned long long>(S.by_key.size()),
         static_cast<unsigned long long>(scanned), S.scanned_total, static_cast<unsigned long long>(flagged), static_cast<unsigned long long>(joint_programs), static_cast<unsigned long long>(w.unscanned),
         S.cache_done.load() ? "" : " (the cache scan is still running)");
    S.win = Window{};
}

std::string describe(uint64_t key) {
    if (!on()) return {};
    State& S = st();
    std::lock_guard lk(S.mu);
    const auto it = S.by_key.find(key);
    if (it == S.by_key.end()) return "cloth probe: this program has not been taken as a static model (a draw this probe has not seen)";
    const Seen& s = it->second;
    std::string t = "cloth probe: ";
    char b[300];
    if (!s.scanned) t += "the vertex stage was not scanned yet (the cache scan is still running or the program is not in it); ";
    else if (s.scan.sine_to_position) {
        std::snprintf(b, sizeof b, "its vertex stage moves the position by a sine of a uniform-fed value (%u sine terms; %s); ", s.scan.sine_terms, words_text(s.scan).c_str());
        t += b;
    } else if (!s.scan.ok) t += "its vertex stage's position output was not found in the SPIR-V; ";
    else t += "its vertex stage has no sine fed by a uniform in the position's dataflow; ";
    if (s.last.int_attr >= 0) {
        std::snprintf(b, sizeof b, "it has a joint attribute the skinned test did not take (attribute %d, NVN format %#x, %u attributes, bone block %d)", s.last.int_attr, s.last.int_fmt, s.last.nvattr, s.last.bone_block);
        t += b;
    } else t += "no integer attribute after the position";
    return t;
}

}  // namespace mkwvk::rt::cloth
