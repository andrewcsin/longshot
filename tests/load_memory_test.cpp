// The memory lines at each map load: gpu/vk/load_memory.h and vk_texture.cpp's load_frame, cut from the source by
// tests/test_load_memory.py (load_frame.inc), driven by a fake game's loading flag, a fake clock, set figures and set import
// counts.
#include "../gpu/vk/load_memory.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); dump(); std::exit(1); } } while (0)

namespace mkwvk {
namespace {
std::vector<std::string> lines;
void dump() {
    for (const auto& l : lines) std::printf("  logged: %s\n", l.c_str());
}

// (the host: MkwVkHost's game_load_state as the game answers it)
int flag_now = 0;
const char* here = "";
const char* next = "";
int state_calls = 0, name_calls = 0;
int game_load_state(char* from, char* to, size_t cap) {
    state_calls++;
    if (cap && (from || to)) {
        name_calls++;
        if (from) std::snprintf(from, cap, "%s", here);
        if (to) std::snprintf(to, cap, "%s", next);
    }
    return flag_now;
}
void logf(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    lines.push_back(buf);
}
// (MkwVkHost's mem_report: the host's mem: line, here only its why)
void mem_report(const char* why) { lines.push_back(std::string("host: ") + why); }
struct FakeHost {
    int (*game_load_state)(char*, char*, size_t);
    void (*mem_report)(const char*);
} fake{game_load_state, mem_report};
const FakeHost* host = &fake;

// (the looks: what the OS, the driver and the pools would say now)
const uint64_t MB = 1ull << 20, GB = 1ull << 30;
load_memory::Figures now;
int looks = 0, edge_looks = 0, budget_lines = 0;
uint64_t total_bytes = 0;
load_memory::Figures load_figures(bool edge) {
    looks++, edge_looks += edge;
    load_memory::Figures f = now;
    f.sys_known = edge && now.sys_known;
    return f;
}
bool vram_usage(uint64_t* used, uint64_t* allowed) {
    *used = now.vram_used, *allowed = now.vram_allowed;
    return now.vram_known;
}
void load_budget_line(const load_memory::Figures&) {
    budget_lines++;
    lines.push_back("budget");
}
// (the imports: vk_memory.cpp's counts so far, as memory_import_counts gives them; and load_memory_active's flag)
load_memory::Imports counts;
int count_reads = 0;
void memory_import_counts(load_memory::Imports* out) { count_reads++, *out = counts; }
void imported(int who, int64_t n, int64_t us) { counts.n[who] += n, counts.us[who] += us; }
std::atomic<bool> load_active{false};
load_memory::Phase load_seen;   // (texture_frame's copy of the phase: the eviction's passes in a load)

#include "load_frame.inc"

int64_t t = 100000;
void present(int64_t ms = 16) {
    t += ms;
    load_frame(t);
}
void run_for(int64_t ms, int64_t every = 16) {
    for (const int64_t end = t + ms; t < end;) present(every);
}
size_t count(const char* prefix) {
    size_t n = 0;
    for (const auto& l : lines) n += l.rfind(prefix, 0) == 0;
    return n;
}
bool has(const char* text) {
    for (const auto& l : lines)
        if (l == text) return true;
    return false;
}
bool starts(size_t i, const char* prefix) { return i < lines.size() && lines[i].rfind(prefix, 0) == 0; }
}  // namespace
}  // namespace mkwvk

int main() {
    using namespace mkwvk;
    now.ram_avail = 8 * GB, now.ram_total = 16 * GB, now.commit_left = 20 * GB, now.private_bytes = 6 * GB, now.working_set = 5 * GB;
    now.vram_used = 3 * GB, now.vram_allowed = 7 * GB, now.sys_used = 2 * GB, now.sys_budget = 8 * GB;
    now.textures = 1 * GB, now.textures_n = 1200, now.staging = 32 * MB, now.staging_n = 2;
    now.ram_known = now.commit_known = now.process_known = now.vram_known = now.sys_known = true;

    // (in play: the flag asked once a present, nothing logged, no look)
    imported(load_memory::Imports::renderer, 50, 900000);   // (before any load: none of the loads' lines count them)
    run_for(3000);
    CHECK(lines.empty());
    CHECK(looks == 0 && count_reads == 0);
    CHECK(state_calls > 150 && name_calls == 0);
    CHECK(!load_active);
    CHECK(!load_seen.active());   // (texture_frame's copy: no pass of a load's in play)

    // (a load starts: its line, the maps asked once, the system heap asked at the edge, the pools' line after it, the host's)
    here = "HyruleField_Child", next = "Market_Child", flag_now = 1;
    present();
    CHECK(lines.size() == 3);
    CHECK(lines[0] == "vk: memory at load 1 start (HyruleField_Child -> Market_Child): RAM 8192 of 16384 MB available, commit 20480 MB "
                      "left; private 6144 MB, working set 5120 MB; VRAM 3072 of 7168 MB; system heap 2048 of 8192 MB; textures 1024 MB "
                      "(1200); staging 32 MB (2)");
    CHECK(lines[1] == "budget");
    CHECK(lines[2] == "host: load 1 start");
    CHECK(name_calls == 1 && edge_looks == 1);
    CHECK(load_active && count_reads == 1);
    CHECK(load_seen.loading && load_seen.n == 1);   // (texture_frame's copy, the same present)
    CHECK(!load_seen.same_map);   // (Hyrule Field to the Market: not a reload)

    // (while it runs: a line every 5 s; the OS asked every 250 ms, not every present)
    const int looks_before = looks;
    now.ram_avail = 3 * GB, now.private_bytes = 9 * GB, now.vram_used = 6 * GB, now.textures = 2 * GB;
    run_for(6000);
    imported(load_memory::Imports::game, 1, 5000), imported(load_memory::Imports::renderer, 3, 45000);
    imported(load_memory::Imports::background, 10, 120000), counts.wait_n += 2, counts.wait_us += 30000;
    run_for(6000);
    CHECK(count_reads == 1);   // (not read while it runs)
    CHECK(count("vk: memory while load 1 runs (5 s in): RAM 3072 of 16384 MB available") == 1);
    CHECK(count("vk: memory while load 1 runs (10 s in): ") == 1);
    CHECK(count("vk: memory while load 1 runs") == 2);
    CHECK(count("host: load 1 running") == 2);
    CHECK(looks - looks_before >= 46 && looks - looks_before <= 52);   // (12 s at a look every 250 ms, the two lines' own)
    CHECK(name_calls == 1);

    // (it ends: the map arrived in, the time it took)
    here = "Market_Child", next = "", flag_now = 0;
    present();
    CHECK(starts(lines.size() - 4, "vk: memory at load 1 end (in Market_Child after 12.0 s): RAM 3072 of 16384 MB available"));
    CHECK(lines[lines.size() - 3] == "vk: imports in load 1 (the 12.0 s it ran): 14 (170.0 ms); on the game's thread 1 (5.0 ms), the "
                                     "renderer's 3 (45.0 ms), in the background 10 (120.0 ms); waits on a background import 2 (30.0 ms)");
    CHECK(lines[lines.size() - 2] == "budget");
    CHECK(lines.back() == "host: load 1 end");
    CHECK(name_calls == 2);
    CHECK(load_active);   // (its arrival's seconds)
    CHECK(!load_seen.loading && load_seen.window);

    // (the arrival: the worst of the load and the 10 s after it; a slow present, the RAM at its lowest a moment)
    present(420);
    now.ram_avail = 1 * GB;
    imported(load_memory::Imports::renderer, 2, 8000);
    run_for(300);
    now.ram_avail = 2 * GB;
    const size_t before_arrival = lines.size();
    run_for(9000);
    CHECK(lines.size() == before_arrival);   // (not yet: 10 s after the end)
    run_for(1000);
    CHECK(count("vk: load 1 arrival") == 1);
    CHECK(count("vk: load 1 arrival (Market_Child, the 10.0 s after its end): RAM available at least 1024 MB, private memory at most 9216 MB, "
                "VRAM at most 6144 MB, textures at most 2048 MB; the slowest present 420 ms of ") == 1);
    CHECK(lines[lines.size() - 3] == "vk: imports in load 1's arrival (the 10.0 s after its end): 2 (8.0 ms); on the game's thread 0 "
                                     "(0.0 ms), the renderer's 2 (8.0 ms), in the background 0 (0.0 ms); waits on a background import 0 "
                                     "(0.0 ms)");
    CHECK(lines[lines.size() - 2] == "budget");   // (what the pools hold once it is over)
    CHECK(lines.back() == "host: load 1 arrival's end");
    CHECK(!load_active && !load_seen.active());

    // (in play again: nothing more, no look)
    const size_t settled_lines = lines.size();
    const int settled_looks = looks;
    run_for(20000);
    CHECK(lines.size() == settled_lines && looks == settled_looks);

    // (a load whose arrival the next load cuts short: that arrival's line first, then the next start's; its worst is its own)
    now.ram_avail = 6 * GB, now.private_bytes = 7 * GB;
    here = "Market_Child", next = "HyruleField_Child", flag_now = 1;
    present();
    run_for(1000);
    here = "HyruleField_Child", next = "", flag_now = 0;
    present();
    CHECK(count("vk: imports in load 2 (the 1.0 s it ran): 0 (0.0 ms)") == 1);
    imported(load_memory::Imports::background, 4, 2500);
    run_for(3000);
    here = "HyruleField_Child", next = "Market_Child", flag_now = 1;
    const size_t cut_at = lines.size();
    present();
    CHECK(starts(cut_at, "vk: load 2 arrival (HyruleField_Child, the 3.0 s after its end, cut short by the next load): RAM available at "
                         "least 6144 MB, private memory at most 7168 MB"));
    CHECK(lines[cut_at + 1] == "vk: imports in load 2's arrival (the 3.0 s after its end, cut short by the next load): 4 (2.5 ms); on the "
                               "game's thread 0 (0.0 ms), the renderer's 0 (0.0 ms), in the background 4 (2.5 ms); waits on a background "
                               "import 0 (0.0 ms)");
    CHECK(lines[cut_at + 2] == "host: load 2 arrival's end, cut short");
    CHECK(starts(cut_at + 3, "vk: memory at load 3 start (HyruleField_Child -> Market_Child): "));
    CHECK(lines.back() == "host: load 3 start");

    CHECK(!load_seen.same_map);
    // (a load that never ends: 12 lines while it runs, then none)
    run_for(120000);
    CHECK(count("vk: memory while load 3 runs") == 12);
    CHECK(has("budget") && budget_lines == (int)count("budget"));
    // (every line but an arrival cut short is followed by the pools' line: 3 starts, 2 ends, 14 while running, 1 arrival)
    CHECK(budget_lines == 3 + 2 + 14 + 1);
    CHECK(count("host: ") == 3 + 2 + 14 + 1 + 1);   // (and the host's line after each, and after the arrival cut short)
    // (the imports' lines: at the 2 ends and the 2 arrivals; none for a load still running)
    CHECK(count("vk: imports in load") == 4 && count("vk: imports in load 3") == 0);

    // (a reload: the map it leaves is the one it loads, so texture_frame lets nothing go for it; the next load to another map does)
    here = "Market_Child", next = "", flag_now = 0;
    run_for(11000);
    here = "Market_Child", next = "Market_Child", flag_now = 1;
    present();
    CHECK(load_seen.loading && load_seen.n == 4 && load_seen.same_map);
    here = "Market_Child", next = "", flag_now = 0;
    run_for(11000);
    here = "Market_Child", next = "HyruleField_Child", flag_now = 1;
    present();
    CHECK(load_seen.loading && load_seen.n == 5 && !load_seen.same_map);

    // (the figures the OS or the driver would not give: n/a, and no commit on Linux)
    load_memory::Figures unknown;
    char line[1024];
    load_memory::format_figures(line, sizeof line, unknown);
    CHECK(std::strcmp(line, "RAM n/a available; private n/a; VRAM n/a; system heap n/a; textures 0 MB (0); staging 0 MB (0)") == 0);
    // (a line cut to its buffer: NUL-ended, the count what was written)
    char small[24];
    CHECK(load_memory::format_figures(small, sizeof small, now) == sizeof small - 1 && std::strlen(small) == sizeof small - 1);

    // (the phases alone: a load at once over, and a flag that stays down)
    load_memory::Phase p;
    CHECK(p.step(false, 0) == load_memory::Edge::none);
    CHECK(p.step(true, 10) == load_memory::Edge::start && p.n == 1 && !p.cut);
    {   // (a loading flag stuck on: the load's hand in the memory ends at kActMaxMs, its phase and lines go on)
        load_memory::Phase q = p;
        CHECK(load_memory::acting(q, 10 + load_memory::kActMaxMs - 1).loading);
        const load_memory::Phase late = load_memory::acting(q, 10 + load_memory::kActMaxMs);
        CHECK(!late.loading && !late.active() && late.n == 1 && q.loading);
        q.loading = false, q.window = true, q.end_ms = 10 + 2 * load_memory::kActMaxMs;   // (once it falls: its arrival's)
        CHECK(load_memory::acting(q, q.end_ms + 1).window);
    }
    CHECK(p.step(false, 20) == load_memory::Edge::end && p.window);
    CHECK(p.step(false, 20 + load_memory::kSettleMs - 1) == load_memory::Edge::none);
    CHECK(p.step(false, 20 + load_memory::kSettleMs) == load_memory::Edge::settled && !p.active());
    CHECK(p.step(false, 1000000) == load_memory::Edge::none);
    // (the eviction's passes for a load, the map-change proposal 03's step 4: none in play, every present while loading, every
    // third in the arrival's window; the pass's own every 10th is dead_targets.h's)
    CHECK(!load_memory::load_pass_due(p, 7) && !load_memory::load_pass_due(p, 9));
    CHECK(p.step(true, 1000010) == load_memory::Edge::start);
    CHECK(load_memory::load_pass_due(p, 7) && load_memory::load_pass_due(p, 8) && load_memory::load_pass_due(p, 9));
    CHECK(p.step(false, 1000020) == load_memory::Edge::end);
    CHECK(load_memory::load_pass_due(p, 9) && !load_memory::load_pass_due(p, 10) && !load_memory::load_pass_due(p, 11));
    CHECK(load_memory::load_pass_due(p, 12));
    CHECK(p.step(false, 1000020 + load_memory::kSettleMs) == load_memory::Edge::settled);
    CHECK(!load_memory::load_pass_due(p, 12));

    // (the old area let go in the loading screen, 03's step 5. Left behind: unused since the load began and made before it)
    CHECK(load_memory::left_behind(99, 50, 100) && !load_memory::left_behind(100, 50, 100) && !load_memory::left_behind(99, 100, 100));
    // (wanted where the arrival would press, never for a reload of the same map)
    CHECK(!load_memory::release_wanted(false, false, 0, false, false));
    CHECK(load_memory::release_wanted(true, false, 0, false, false) && load_memory::release_wanted(false, true, 0, false, false));
    CHECK(load_memory::release_wanted(false, false, 1, false, false) && load_memory::release_wanted(false, false, 0, true, false));
    CHECK(!load_memory::release_wanted(true, true, 2, true, true));
    // (the room: half the budget before an arrival has been seen, then what the largest made, at most three quarters)
    CHECK(load_memory::arrival_room(2560 * MB, 0) == 1280 * MB);
    CHECK(load_memory::arrival_room(2560 * MB, 700 * MB) == 700 * MB);
    CHECK(load_memory::arrival_room(2560 * MB, 2400 * MB) == 1920 * MB);
    // (the target: the lower of the budget now and the last arrival's lowest, less the room; 512 MB at least)
    CHECK(load_memory::release_to(2560 * MB, 0, 1280 * MB) == 1280 * MB);
    CHECK(load_memory::release_to(2560 * MB, 2000 * MB, 700 * MB) == 1300 * MB);
    CHECK(load_memory::release_to(1000 * MB, 0, 700 * MB) == 512 * MB);
    CHECK(load_memory::per_present(512 * MB, 0) == 256 * MB);   // (half the cap, the queue empty)
    CHECK(load_memory::per_present(512 * MB, 400 * MB) == 112 * MB);   // (no more than the queue's room)
    CHECK(load_memory::per_present(512 * MB, 600 * MB) == 0);   // (a queue past its cap: nothing this present)
    // (the pass's stop for it: no target; down to it; this present's share chosen; everything chosen, or a total that drifted under)
    CHECK(load_memory::release_met(0, 3000 * MB, 0, 0, 256 * MB));
    CHECK(!load_memory::release_met(1000 * MB, 3000 * MB, 0, 0, 256 * MB));
    CHECK(!load_memory::release_met(1000 * MB, 3000 * MB, 1999 * MB, 255 * MB, 256 * MB));
    CHECK(load_memory::release_met(1000 * MB, 3000 * MB, 2000 * MB, 0, 256 * MB));
    CHECK(load_memory::release_met(1000 * MB, 3000 * MB, 100 * MB, 256 * MB, 256 * MB));
    CHECK(load_memory::release_met(1000 * MB, 3000 * MB, 3100 * MB, 0, 256 * MB));
    {   // (a run's loads: the first wanted only on an integrated GPU here; what an arrival made is learned; an arrival that evicted
        // for the budget makes the next load's release wanted on any GPU; a reload never)
        load_memory::Phase q;
        load_memory::Release r;
        uint64_t made = 5000 * MB, present_no = 1000;
        const auto step = [&](bool flag, int64_t ms, bool integrated = false) {
            q.step(flag, ms);
            r.present(q, ++present_no, made, integrated, false, 0);
        };
        step(false, 0);
        step(true, 10);   // (a start, on a discrete card with room: not wanted)
        CHECK(r.n == 1 && r.start_present == present_no && !r.wanted && r.target(q, 2560 * MB) == 0);
        made += 300 * MB;
        step(false, 20);   // (its end: the arrival's window)
        r.saw(q, 2200 * MB), r.saw(q, 2000 * MB), r.saw(q, 2400 * MB);
        r.evicted(q, 12);
        made += 600 * MB;
        step(false, 20 + load_memory::kSettleMs);   // (settled: 900 MB made by the load and its arrival, the lowest budget 2000)
        CHECK(r.learned == 900 * MB && r.last_low == 2000 * MB && r.last_evicted && r.window_low == 0);
        step(true, 20000);   // (the next load: its arrival evicted for the budget, so wanted)
        CHECK(r.n == 2 && r.wanted);
        CHECK(r.target(q, 2560 * MB) == 1100 * MB);   // (min(2560, 2000) less 900)
        made += 300 * MB;
        step(true, 20100);   // (the load makes 300 MB in its loading screen: the textures hold that much of the room already)
        CHECK(r.room(2560 * MB) == 600 * MB && r.target(q, 2560 * MB) == 1400 * MB);
        r.evicted(q, 5), r.saw(q, 900 * MB);   // (in the loading screen: neither is the arrival's)
        step(false, 21000);
        CHECK(r.target(q, 2560 * MB) == 0);   // (in the arrival: none)
        step(false, 21000 + load_memory::kSettleMs);
        CHECK(!r.last_evicted && r.last_low == 0 && r.learned == 900 * MB);   // (no eviction, no budget seen, 300 MB made: under 900)
        step(true, 40000);
        CHECK(r.n == 3 && !r.wanted);   // (a discrete card with room, the last arrival calm: not wanted)
        step(false, 41000);
        step(true, 42000, true);   // (the next, on an integrated GPU, cuts that arrival short: closed, then wanted)
        CHECK(r.n == 4 && r.wanted && r.start_present == present_no);
        q.same_map = true;
        step(false, 43000);
        step(false, 43000 + load_memory::kSettleMs);
        step(true, 60000, true);   // (a reload of the same map: never)
        CHECK(r.n == 5 && !r.wanted && r.target(q, 2560 * MB) == 0);
    }
    {   // (a loading flag stuck past kActMaxMs, as the passes see it: the release closes there, and the arrival that follows once
        // the flag falls acts again; its close counts its budget, not the stuck screen's textures into learned)
        load_memory::Phase s;
        load_memory::Release r;
        uint64_t made = 1000 * MB, present_no = 0;
        const auto step = [&](bool flag, int64_t ms) {
            s.step(flag, ms);
            r.present(load_memory::acting(s, ms), ++present_no, made, false, false, 0);
        };
        step(true, 100);
        made += 400 * MB;
        step(true, 100 + load_memory::kActMaxMs);   // (its hand ends: closed, 400 MB learned)
        CHECK(r.learned == 400 * MB && !r.was_active);
        made += 3000 * MB;   // (what the stuck screen made after)
        step(false, 100 + 2 * load_memory::kActMaxMs);   // (the flag falls: the arrival's window, acting)
        CHECK(r.was_active);
        r.saw(load_memory::acting(s, 100 + 2 * load_memory::kActMaxMs), 1500 * MB);
        step(false, 100 + 2 * load_memory::kActMaxMs + load_memory::kSettleMs);
        CHECK(r.learned == 400 * MB && r.last_low == 1500 * MB && !r.was_active);
    }
    // (the imports' difference, and a line cut to its buffer)
    load_memory::Imports a, b2;
    b2.n[0] = 3, b2.us[0] = 1500, b2.n[2] = 7, b2.us[2] = 700, b2.wait_n = 1, b2.wait_us = 400;
    a.n[0] = 1, a.us[0] = 500, a.n[2] = 2, a.us[2] = 200;
    const load_memory::Imports d = b2.since(a);
    CHECK(d.n[0] == 2 && d.us[0] == 1000 && d.n[1] == 0 && d.n[2] == 5 && d.us[2] == 500 && d.wait_n == 1 && d.wait_us == 400);
    CHECK(load_memory::format_imports(small, sizeof small, 1, false, 1.0, false, d) == sizeof small - 1 && std::strlen(small) == sizeof small - 1);
    std::printf("ok: load_frame's lines at a load's edges, while it runs and at its arrival, its imports; the phases and the eviction's passes in a load\n");
    return 0;
}
