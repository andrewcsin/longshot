// The memory lines at each map load: gpu/vk/load_memory.h and vk_texture.cpp's load_frame, cut from the source by
// tests/test_load_memory.py (load_frame.inc), driven by a fake game's loading flag, a fake clock and set figures.
#include "../gpu/vk/load_memory.h"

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
struct FakeHost {
    int (*game_load_state)(char*, char*, size_t);
} fake{game_load_state};
const FakeHost* host = &fake;

void logf(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    lines.push_back(buf);
}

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
    run_for(3000);
    CHECK(lines.empty());
    CHECK(looks == 0);
    CHECK(state_calls > 150 && name_calls == 0);

    // (a load starts: its line, the maps asked once, the system heap asked at the edge, the pools' line after it)
    here = "HyruleField_Child", next = "Market_Child", flag_now = 1;
    present();
    CHECK(lines.size() == 2);
    CHECK(lines[0] == "vk: memory at load 1 start (HyruleField_Child -> Market_Child): RAM 8192 of 16384 MB available, commit 20480 MB "
                      "left; private 6144 MB, working set 5120 MB; VRAM 3072 of 7168 MB; system heap 2048 of 8192 MB; textures 1024 MB "
                      "(1200); staging 32 MB (2)");
    CHECK(lines[1] == "budget");
    CHECK(name_calls == 1 && edge_looks == 1);

    // (while it runs: a line every 5 s; the OS asked every 250 ms, not every present)
    const int looks_before = looks;
    now.ram_avail = 3 * GB, now.private_bytes = 9 * GB, now.vram_used = 6 * GB, now.textures = 2 * GB;
    run_for(12000);
    CHECK(count("vk: memory while load 1 runs (5 s in): RAM 3072 of 16384 MB available") == 1);
    CHECK(count("vk: memory while load 1 runs (10 s in): ") == 1);
    CHECK(count("vk: memory while load 1 runs") == 2);
    CHECK(looks - looks_before >= 46 && looks - looks_before <= 52);   // (12 s at a look every 250 ms, the two lines' own)
    CHECK(name_calls == 1);

    // (it ends: the map arrived in, the time it took)
    here = "Market_Child", next = "", flag_now = 0;
    present();
    CHECK(starts(lines.size() - 2, "vk: memory at load 1 end (in Market_Child after 12.0 s): RAM 3072 of 16384 MB available"));
    CHECK(lines.back() == "budget");
    CHECK(name_calls == 2);

    // (the arrival: the worst of the load and the 10 s after it; a slow present, the RAM at its lowest a moment)
    present(420);
    now.ram_avail = 1 * GB;
    run_for(300);
    now.ram_avail = 2 * GB;
    const size_t before_arrival = lines.size();
    run_for(9000);
    CHECK(lines.size() == before_arrival);   // (not yet: 10 s after the end)
    run_for(1000);
    CHECK(count("vk: load 1 arrival") == 1);
    CHECK(count("vk: load 1 arrival (Market_Child, the 10.0 s after its end): RAM available at least 1024 MB, private memory at most 9216 MB, "
                "VRAM at most 6144 MB, textures at most 2048 MB; the slowest present 420 ms of ") == 1);
    CHECK(lines.back() == "budget");   // (what the pools hold once it is over)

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
    run_for(3000);
    here = "HyruleField_Child", next = "Market_Child", flag_now = 1;
    const size_t cut_at = lines.size();
    present();
    CHECK(starts(cut_at, "vk: load 2 arrival (HyruleField_Child, the 3.0 s after its end, cut short by the next load): RAM available at "
                         "least 6144 MB, private memory at most 7168 MB"));
    CHECK(starts(cut_at + 1, "vk: memory at load 3 start (HyruleField_Child -> Market_Child): "));
    CHECK(lines.back() == "budget");

    // (a load that never ends: 12 lines while it runs, then none)
    run_for(120000);
    CHECK(count("vk: memory while load 3 runs") == 12);
    CHECK(has("budget") && budget_lines == (int)count("budget"));
    // (every line but an arrival cut short is followed by the pools' line: 3 starts, 2 ends, 14 while running, 1 arrival)
    CHECK(budget_lines == 3 + 2 + 14 + 1);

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
    CHECK(p.step(false, 20) == load_memory::Edge::end && p.window);
    CHECK(p.step(false, 20 + load_memory::kSettleMs - 1) == load_memory::Edge::none);
    CHECK(p.step(false, 20 + load_memory::kSettleMs) == load_memory::Edge::settled && !p.active());
    CHECK(p.step(false, 1000000) == load_memory::Edge::none);
    std::printf("ok: load_frame's lines at a load's edges, while it runs and at its arrival; the phases\n");
    return 0;
}
