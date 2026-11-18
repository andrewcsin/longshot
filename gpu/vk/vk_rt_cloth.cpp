// (see vk_rt_cloth.h)
#include "vk_rt_cloth.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "rt_cloth_scan.h"
#include "vk_rt_casters.h"
#include "vk_internal.h"
#include "vk_rt.h"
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
    // (the capture's: this frame's budget and the sums since the last line)
    uint64_t fix_frame = ~0ull, fix_used = 0;
    uint64_t fix_taken_n[2] = {}, fix_tris[2] = {}, fix_far = 0, fix_cap = 0, fix_not_ready_n = 0, fix_frames = 0, fix_unknown = 0, fix_cut_refused_n = 0, fix_cut_taken_n = 0;
    std::unordered_set<uint64_t> asked, unknown;   // (the programs flagged() was asked of; those of them with no scan yet)
    std::atomic<bool> retrying{false};
    std::chrono::steady_clock::time_point last_retry{};
    uint64_t retries = 0, read_by_retry = 0;
    std::atomic<bool> cache_started{false}, cache_done{false};
    size_t scanned_total = 0;
    std::vector<std::pair<uint64_t, uint64_t>> flagged_programs;   // (key, variant of each program of the cache whose vertex stage sways: the capture's stages are made for these at the start)
    std::unordered_set<uint64_t> frame_class;   // (the flagged programs whose sine is fed by a frame word: wind and time, Scan::frame_word; id_of)
    uint64_t taken_by_class[2] = {};            // (draws taken: [0] programs fed by an object's own words alone, [1] by a frame word)
    uint64_t tight_left = 0;                    // (asks answered not-swaying by clothscan=1 for a program fed by an object's own words alone)
    uint64_t start_flagged = 0, start_ready = 0;                   // (the capture's stages ready after the start's making against the programs flagged; ~0: not made yet)
    bool start_made = false, prepared_run = false;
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

/// The cache scanned (S.cache_done): with `wanted` the capture's stages of the flagged programs among them are made (scene_xfb_prepare), and the start line says how many are ready
size_t make_stages(State& S, const char* who, const std::unordered_set<uint64_t>* wanted) {
    std::vector<std::pair<uint64_t, uint64_t>> list, mine;
    size_t frame = 0;
    {
        std::lock_guard lk(S.mu);
        list = S.flagged_programs;
        frame = S.frame_class.size();
    }
    if (wanted)
        for (const auto& kv : list)
            if (wanted->count(id_of(kv.first, kv.second))) mine.push_back(kv);
    const size_t ready = wanted && fix_on() ? scene_xfb_prepare(mine) : 0;
    {
        std::lock_guard lk(S.mu);
        S.start_flagged = list.size(), S.start_ready = ready, S.start_made = true;
    }
    logf("vk: rt cloth: %s: the program cache's vertex stages scanned (%zu in all so far); the capture's stages ready at the start: %zu of the %zu programs flagged (%zu of them fed by the frame's wind and time words, the rest by an object's own: clothscan=1 takes the first alone)%s", who, st().scanned_total, ready, list.size(), frame,
         wanted ? " (those of the preparation's notes made now; the rest at first sight)" : " (play makes a stage at its program's first draw)");
    return ready;
}

/// The program cache's vertex stages scanned on the calling thread. With `wanted` (the preparation: the programs its notes name) the capture's stages of the flagged ones among them are made too (scene_xfb_prepare); play's start only counts, and makes a stage when its program is first drawn
size_t scan_cache_run(State& S, const char* who, const std::unordered_set<uint64_t>* wanted) {
    program_cache_each([&](const KeptProgram& k) {
        if (k.mesh) return;
        for (const auto& st : k.stages) {
            if (st.first != VK_SHADER_STAGE_VERTEX_BIT) continue;
            const Scan sc = scan_vertex(st.second.data(), st.second.size());
            std::lock_guard lk(S.mu);
            S.scans[id_of(k.key, k.variant)] = sc;
            S.scanned_total++;
            if (sc.ok && sc.sine_to_position) {
                S.flagged_programs.emplace_back(k.key, k.variant);
                if (sc.frame_word) S.frame_class.insert(id_of(k.key, k.variant));
            }
            break;
        }
    });
    S.cache_done = true;
    return make_stages(S, who, wanted);
}

void scan_cache(State& S) {
    if (S.cache_started.exchange(true)) return;
    std::thread([&S] { scan_cache_run(S, "play", nullptr); }).detach();
}

/// The programs asked of and not read (the cache was empty or short at the start, or they were made since): the cache is read again, for them alone, every minute while there are any. A program is never taken as "not swaying" for want of being read
void retry_unread(State& S) {
    if (!S.cache_done.load() || S.retrying.load()) return;
    const auto now = std::chrono::steady_clock::now();
    if (S.unknown.empty() || now - S.last_retry < std::chrono::seconds(60)) return;
    S.last_retry = now;
    if (S.retrying.exchange(true)) return;
    const std::unordered_set<uint64_t> wanted = S.unknown;   // (S.mu held by the caller)
    S.retries++;
    std::thread([&S, wanted] {
        uint64_t got = 0;
        program_cache_each([&](const KeptProgram& k) {
            if (k.mesh || !wanted.count(id_of(k.key, k.variant))) return;
            for (const auto& st : k.stages) {
                if (st.first != VK_SHADER_STAGE_VERTEX_BIT) continue;
                const Scan sc = scan_vertex(st.second.data(), st.second.size());
                std::lock_guard lk(S.mu);
                S.scans[id_of(k.key, k.variant)] = sc;
                S.scanned_total++, S.read_by_retry++, got++;
                S.unknown.erase(id_of(k.key, k.variant));
                break;
            }
        });
        static std::atomic<int> told{0};
        if (got && told++ < 20) logf("vk: rt cloth: %llu programs that had not been read were read from the program cache on a retry", static_cast<unsigned long long>(got));
        S.retrying = false;
    }).detach();
}

}  // namespace

bool on() {
    static const bool v = env_on("RX_VK_RT_CLOTH_PROBE");
    return v;
}

bool scan_tight() {
    static const bool env = env_on("RX_VK_RT_CLOTH_SCAN");
    const int word = casters::clothscan_word();
    return word >= 0 ? word != 0 : env;   // (default off: the loose scan, as before; clothscan=1 / RX_VK_RT_CLOTH_SCAN=1 take the programs fed by a frame word alone)
}

bool prepare_on() {
    static const bool v = [] {
        const char* e = getenv("RX_VK_RT_CLOTH_PREPARE");
        return !e || !*e || atoi(e) != 0;   // (the preparation's part alone: RX_VK_RT_CLOTH_PREPARE=0 leaves the capture out of it, play's capture stays as it is)
    }();
    return v;
}

size_t prepare_run(const std::vector<std::pair<uint64_t, uint64_t>>& note_programs) {
    State& S = st();
    if (!prepare_on() || !fix_on()) return 0;
    std::unordered_set<uint64_t> wanted;
    for (const auto& kv : note_programs) wanted.insert(id_of(kv.first, kv.second));
    if (!S.cache_started.exchange(true)) return scan_cache_run(S, "preparation", &wanted);
    // (the scan the translate hook began first, as it does in a preparation: its cache read is waited for, and the stages are made from it. Returning here, as it once did, made none: "0 capturing vertex stages made", 2026-11-17)
    for (int i = 0; i < 6000 && !S.cache_done.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return S.cache_done.load() ? make_stages(S, "preparation", &wanted) : 0;
}

int prepare_class(uint64_t key, uint64_t variant) {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.frame_class.count(id_of(key, variant)) ? 1 : 0;
}

bool fix_on() {
    static const bool env = [] {
        const char* e = getenv("RX_VK_RT_CLOTH");
        return !e || !*e || atoi(e) != 0;   // (on unless RX_VK_RT_CLOTH=0: run with the owner on 2026-11-17, no fault in three sessions; cloth=0 is the kill switch)
    }();
    const int word = casters::cloth_word();
    return word >= 0 ? word != 0 : env;
}

int flagged(uint64_t key, uint64_t variant) {
    // (a program's answer is known once it is read: kept per thread, so the draws of a frame ask a hash and not the scan's lock, the asked set and the scan table: 0 not swaying, 1 by any uniform, 2 by a frame word)
    static thread_local std::unordered_map<uint64_t, int8_t> known;
    const uint64_t id = id_of(key, variant);
    if (const auto hit = known.find(id); hit != known.end()) return hit->second == 0 ? 0 : hit->second == 2 || !scan_tight() ? 1 : 0;
    State& S = st();
    scan_cache(S);
    std::lock_guard lk(S.mu);
    S.asked.insert(id);
    const auto it = S.scans.find(id);
    if (it == S.scans.end()) {
        S.fix_unknown++;
        S.unknown.insert(id);
        retry_unread(S);
        return -1;
    }
    known[id] = !it->second.ok || !it->second.sine_to_position ? 0 : it->second.frame_word ? 2 : 1;
    if (!it->second.ok || !it->second.sine_to_position) return 0;
    if (scan_tight() && !it->second.frame_word) {   // (clothscan=1: a sine of an object's own words alone is not the wind)
        S.tight_left++;
        return 0;
    }
    return 1;
}

int admit(uint64_t frame, float distance, uint32_t triangles) {
    static const uint64_t cap = [] {
        const char* e = getenv("RX_VK_RT_CLOTH_TRIS");
        const long v = e && *e ? atol(e) : 60000;
        return static_cast<uint64_t>(std::clamp<long>(v, 1000, 1000000));
    }();
    static const float range = [] {
        const char* e = getenv("RX_VK_RT_CLOTH_RANGE");
        const double v = e && *e ? atof(e) : 120.0;
        return static_cast<float>(std::clamp(v, 5.0, 5000.0));
    }();
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.fix_frame != frame) S.fix_frame = frame, S.fix_used = 0, S.fix_frames++;
    // (nearest first: the draws come in the game's order, not the camera's, so the distance a draw may have shrinks as the budget fills: the first of a full frame are taken whatever their distance within the range, the last only if they are near)
    const float share = static_cast<float>(S.fix_used) / static_cast<float>(cap);
    const float reach = range * std::max(0.1f, 1.0f - 0.9f * share);
    if (S.fix_used + triangles > cap) return S.fix_cap++, 2;
    if (distance > reach) return S.fix_far++, 1;
    S.fix_used += triangles;
    return 0;
}

void fix_not_ready() {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.fix_not_ready_n++;
}

void fix_cut_refused() {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.fix_cut_refused_n++;
}

void fix_taken(uint32_t triangles, bool cascade, bool cut_out, uint64_t key, uint64_t variant) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.taken_by_class[S.frame_class.count(id_of(key, variant)) ? 1 : 0]++;
    S.fix_cut_taken_n += cut_out;
    S.fix_taken_n[cascade ? 1 : 0]++, S.fix_tris[cascade ? 1 : 0] += triangles;
}

void fix_report(uint64_t presents) {
    if (presents % 600 != 0) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.fix_frames) return;
    const double f = static_cast<double>(S.fix_frames);
    logf("vk: rt cloth: capture %s (stages ready at the start %llu of the %llu programs flagged%s): a frame has %.1f draws of the swaying cloth taken (%.0f triangles; pre-pass %.1f, cascades %.1f), %.1f left out for the cap, %.1f for the distance, %.1f asked and not captured (the "
         "capturing vertex stage was not ready), %.1f cut-outs left to their rest shape (their cut does not go with the capture: bits not made yet, or not bits), %.1f draws of programs not read yet; programs read %llu of the %llu drawn (%llu not read, %llu retries of the cache, %llu read by them: a blind scan shows here); of the draws taken %.1f are cut-outs with their baked bits and the rest are solid; the draws taken are of programs fed by the frame's wind and time words %.1f, by an object's own words alone %.1f (clothscan=%d: %llu asks of the second kind answered not swaying)", fix_on() ? "on" : "off", static_cast<unsigned long long>(S.start_ready), static_cast<unsigned long long>(S.start_flagged), S.start_made ? "" : ", not made yet", static_cast<double>(S.fix_taken_n[0] + S.fix_taken_n[1]) / f,
         static_cast<double>(S.fix_tris[0] + S.fix_tris[1]) / f, static_cast<double>(S.fix_taken_n[0]) / f, static_cast<double>(S.fix_taken_n[1]) / f, static_cast<double>(S.fix_cap) / f,
         static_cast<double>(S.fix_far) / f, static_cast<double>(S.fix_not_ready_n) / f, static_cast<double>(S.fix_cut_refused_n) / f, static_cast<double>(S.fix_unknown) / f, static_cast<unsigned long long>(S.asked.size() - S.unknown.size()), static_cast<unsigned long long>(S.asked.size()), static_cast<unsigned long long>(S.unknown.size()), static_cast<unsigned long long>(S.retries), static_cast<unsigned long long>(S.read_by_retry), static_cast<double>(S.fix_cut_taken_n) / f, static_cast<double>(S.taken_by_class[1]) / f, static_cast<double>(S.taken_by_class[0]) / f, scan_tight() ? 1 : 0, static_cast<unsigned long long>(S.tight_left));
    S.taken_by_class[0] = S.taken_by_class[1] = S.tight_left = 0;
    S.fix_taken_n[0] = S.fix_taken_n[1] = S.fix_tris[0] = S.fix_tris[1] = S.fix_cap = S.fix_far = S.fix_not_ready_n = S.fix_frames = S.fix_unknown = S.fix_cut_refused_n = S.fix_cut_taken_n = 0;
}

void program_translated(uint64_t key, uint64_t variant, const std::vector<uint32_t>& vertex_spirv) {
    if (!on() && !fix_on()) return;
    const Scan sc = scan_vertex(vertex_spirv.data(), vertex_spirv.size());
    State& S = st();
    std::lock_guard lk(S.mu);
    S.scans[id_of(key, variant)] = sc;
    S.scanned_total++;
    S.unknown.erase(id_of(key, variant));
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
