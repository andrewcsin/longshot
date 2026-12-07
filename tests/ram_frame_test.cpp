// SPDX-License-Identifier: GPL-3.0-or-later
// tests/test_ram_pressure.py puts vk_texture.cpp's ram_sample (its Windows part) and ram_frame where ACTUAL is and runs the
// cases below against a fake GlobalMemoryStatusEx and low-memory notification: what a readable look does to the hold and its
// valves, what a look that could not be read does, and what the test cap does (BeanBot, #3456 L2, L4, L5, L7).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "gpu/vk/ram_pressure.h"

namespace fixture {
void require(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", why);
        std::exit(1);
    }
}
// (Windows' calls, as the sampler makes them)
using BOOL = int;
using DWORD = unsigned long;
using HANDLE = void*;
constexpr BOOL FALSE = 0;
constexpr int LowMemoryResourceNotification = 0;
struct MEMORYSTATUSEX {
    DWORD dwLength;
    uint64_t ullAvailPhys, ullTotalPhys, ullAvailPageFile;
};
constexpr uint64_t MB = 1ull << 20;
bool status_ok = true, low_set = false;
uint64_t avail_mb = 8000, page_file_mb = 20000;
BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX* m) {
    if (!status_ok || m->dwLength != sizeof *m) return FALSE;
    m->ullAvailPhys = avail_mb * MB, m->ullTotalPhys = 16384 * MB, m->ullAvailPageFile = page_file_mb * MB;
    return 1;
}
int notification;
HANDLE CreateMemoryResourceNotification(int) { return &notification; }
BOOL QueryMemoryResourceNotification(HANDLE h, BOOL* set) {
    if (h != &notification) return FALSE;
    *set = low_set;
    return 1;
}
// (the commit room: what the look's own figure was, and how far up the page files' growth was asked for)
uint64_t room_asked_avail = 0, room_asked_up_to = 0;
uint64_t commit_room_of(uint64_t avail_page_file, uint64_t up_to) {
    room_asked_avail = avail_page_file, room_asked_up_to = up_to;
    return avail_page_file;
}
uint64_t commit_reserve() { return 2560 * MB; }
uint64_t ram_avail_reserve() { return 1536 * MB; }
// (what ram_frame publishes and asks)
uint64_t frame_no = 1, total_bytes = 0;
std::atomic<uint64_t> ram_shortfall_bytes{0}, ram_shortfall_seq{0};
bool ram_pressed = false, ram_commit_short = false;
enum : uint8_t { kFlushAll = 1, kFlushVram = 2, kFlushRam = 4, kFlushCommit = 8 };
uint8_t arenas_flush = 0;
constexpr bool kWindows = true;
ram_pressure::Hold ram_hold;
uint64_t ram_held = UINT64_MAX;
ram_pressure::Sample ram_seen;
bool ram_hold_caps() { return false; }   // (a discrete card)
int capture_trims = 0, asks = 0;
void memory_capture_arena_pressure() { capture_trims++; }
bool vram_usage(uint64_t* used, uint64_t* allowed) { return *used = 0, *allowed = 0, true; }
namespace mem_account {
enum Ledger : int { VRAM = 0, RAM = 1 };
struct Ask {
    Ledger ledger = VRAM;
    uint64_t want = 0;
    int level = 0;
    bool entered = false;
    bool ram_hold = false;
};
}  // namespace mem_account
uint64_t account_ask(const mem_account::Ask& a, uint64_t, uint64_t) {
    require(a.entered && a.want, "the hold's entry asks the arbiter for its shortfall");
    require(a.ram_hold, "the hold's entry asks as the RAM hold: the pools let go only what is in system RAM (L1)");
    asks++;
    return 0;
}
std::string last_line;
void logf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    last_line = buf;
}

/* ACTUAL */

int64_t now_ms = 1000;
// One look: a present half a second after the last, so a sample is due
void look() {
    frame_no++, now_ms += 600;
    ram_frame(now_ms);
}

int run(const std::string& test) {
    if (test == "enter") {
        look();
        require(!ram_pressed && ram_held == UINT64_MAX, "a PC with room: no hold");
        require(room_asked_avail == 20000 * MB, "the commit room is the look's own figure, from the same GlobalMemoryStatusEx");
        require(room_asked_up_to == 2560 * MB + ram_pressure::kClearMargin,
                "the page files' growth is asked up to where the hold steps back, not only to the reserve (L2)");
        avail_mb = 1000;
        look();
        require(!ram_pressed && ram_shortfall_bytes.load() == 0, "one short look on Windows: nothing yet, nothing published");
        look();
        require(ram_pressed && ram_shortfall_bytes.load() == 536 * MB, "two short looks: the hold, 536 MB short");
        require(arenas_flush == kFlushRam, "the hold begins on the RAM: the arenas in system RAM, not VRAM's (L1)");
        require(asks == 1 && capture_trims == 1, "the arbiter asked once, the capture arena trimmed");
        require(last_line.find("the RAM hold begins, 536 MB short") != std::string::npos, "its line");
        avail_mb = 8000;
        look();
        require(!ram_pressed && ram_shortfall_bytes.load() == 0, "room again: the hold ends");
        require(last_line.find("the RAM hold ends after 0.6 s") != std::string::npos, "its end said, with how long it held");
    } else if (test == "commit") {
        page_file_mb = 1000;
        look();
        look();
        require(ram_pressed && (arenas_flush & kFlushCommit) && ram_commit_short,
                "the hold begins on Windows' commit: VRAM's arenas too");
    } else if (test == "later") {
        // a hold that began on the RAM, then commit short at a later look: VRAM's arenas then, once (the cold review)
        avail_mb = 1000;
        look();
        look();
        require(ram_pressed && arenas_flush == kFlushRam && !ram_commit_short, "the hold begins on the RAM alone");
        arenas_flush = 0;
        page_file_mb = 1000;
        look();
        require(ram_pressed && arenas_flush == kFlushCommit && ram_commit_short, "commit short later in the hold: VRAM's arenas too");
        arenas_flush = 0;
        look();
        require(arenas_flush == 0 && ram_commit_short, "still short: asked once, not at every look");
        page_file_mb = 20000;
        look();
        require(ram_pressed && !ram_commit_short, "commit back, the RAM still short: VRAM's arenas wait their 30 s again");
        avail_mb = 8000;
        look();
        require(!ram_pressed && !ram_commit_short, "the hold over: no commit flag left behind");
    } else if (test == "failed") {
        avail_mb = 1000;
        look();
        status_ok = false;
        look();   // (between two short looks: they are not in a row)
        status_ok = true;
        look();
        require(!ram_pressed, "a look that could not be read between two short ones: no entry (L4)");
        look();
        require(ram_pressed, "two readable short looks in a row: the hold");
        const uint64_t seq = ram_shortfall_seq.load();
        status_ok = false;
        for (int i = 1; i < ram_pressure::kFailedMax; i++) look();
        require(ram_pressed && ram_shortfall_bytes.load() == 536 * MB, "a few looks not read: the hold stays");
        look();
        require(!ram_pressed && ram_held == UINT64_MAX && ram_shortfall_bytes.load() == 0 && ram_shortfall_seq.load() > seq,
                "kFailedMax looks not read: the hold ends and the valves hear none (L4)");
    } else if (test == "low") {
        avail_mb = 1700, low_set = true;
        look();
        look();
        require(ram_pressed, "Windows' low-memory notice: short whatever the figure");
    } else if (test == "cap") {
        // (RX_VK_TEST_RAM_AVAIL_MB, read once: 1000 plays a 16 GB PC's hold on this one; "off" is no cap)
        const char* e = std::getenv("RX_VK_TEST_RAM_AVAIL_MB");
        const bool capped = e && std::strcmp(e, "1000") == 0;
        look();
        look();
        require(ram_pressed == capped, capped ? "capped at 1000 MB: the hold" : "not a whole number: no cap, no hold (L5)");
        require(ram_seen.avail == (capped ? 1000 : 8000) * MB, "the look the lines say");
    } else {
        require(false, "a case");
    }
    return 0;
}
}  // namespace fixture

int main(int argc, char** argv) {
    fixture::require(argc == 2, "a case");
    const int r = fixture::run(argv[1]);
    std::printf("ok: %s\n", argv[1]);
    return r;
}
