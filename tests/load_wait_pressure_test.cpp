// SPDX-License-Identifier: GPL-3.0-or-later
// The safety net of the load default (gpu/vk/vk_programs.cpp load_wait_note and its state, cut from the source by
// tests/test_load_wait_pressure.py) on stand-ins for the RAM available, the log and the marker's folder. A first use's wait for
// its load while the PC's RAM was short is the memory's doing, not the driver's: it counts neither toward
// longshot_load_start.txt nor toward the strike, and the log says so once. Waits with RAM to spare (or RAM not known) count as
// before: one session over kNowMs still leaves the marker. Run as: load_wait_pressure_test <case> <folder>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../gpu/vk/load_default.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "CHECK failed line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

std::string folder;
uint64_t avail_mb = 0;
int avail_asked = 0;
std::vector<std::string> lines;
std::atomic<bool> struck_last_session{false};
bool precompile_wanted() { return true; }
std::string load_fallback_path() { return folder + "/longshot_load_start.txt"; }
uint64_t available_ram_mb() { return avail_asked++, avail_mb; }
void logf(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    lines.push_back(buf);
}
#include "load_wait_note.inc"

static bool marker() { return load_default::marker_there(load_fallback_path()); }
static bool strike() { return load_default::marker_there(load_default::strike_path(load_fallback_path())); }
static void waits(int n, double ms) {
    for (int i = 0; i < n; i++) load_wait_note((int64_t)(ms * 1e6));
}
static int lines_with(const char* text) {
    int n = 0;
    for (const std::string& l : lines) n += l.find(text) != std::string::npos;
    return n;
}
// (kReserveMb: load_default.h kShortRamMb, linux_pressure.h's 1536 MB reserve)
static const uint64_t kShortMb = 900, kRoomMb = 8000, kReserveMb = 1536;

int main(int argc, char** argv) {
    CHECK(argc == 3);
    folder = argv[2];
    const std::string c = argv[1];
    CHECK(!marker() && !strike());
    if (c == "short") {
        // 3 s of long waits, every one under the reserve (a session played while other programs held the RAM: waits 17-30
        // times longer, 2,034 ms of them in one session on a 32 GB PC): no marker, no strike, one line with the figures
        avail_mb = kShortMb;
        waits(30, 100);
        CHECK(!marker() && !strike());
        char want[128];
        std::snprintf(want, sizeof want, "%llu MB of RAM available", (unsigned long long)kShortMb);
        CHECK(lines.size() == 1 && lines_with(want) == 1);
        std::snprintf(want, sizeof want, "under %llu MB", (unsigned long long)kReserveMb);
        CHECK(lines_with(want) == 1 && lines_with("not counted") == 1);
        // short waits (not counted by the net anyway) do not read the RAM
        const int asked = avail_asked;
        waits(50, 10);
        CHECK(avail_asked == asked && !marker());
    } else if (c == "room") {
        // the same waits with RAM to spare: the strike past kStrikeMs, the marker past kNowMs in this one session
        avail_mb = kRoomMb;
        waits(6, 100);
        CHECK(strike() && !marker());
        waits(15, 100);
        CHECK(marker() && lines_with("longshot_load_start.txt") == 1 && lines_with("not counted") == 0);
    } else if (c == "unknown") {
        // the RAM not known (compute_gate.h kUnknownMB): counted, as before
        avail_mb = UINT64_MAX;
        waits(21, 100);
        CHECK(marker() && lines_with("not counted") == 0);
    } else if (c == "mixed") {
        // waits while RAM was short add nothing to the ones that count, nor to the longest: 1.6 s short, then 1.5 s with room
        // is a strike only
        avail_mb = kShortMb;
        waits(4, 400);
        avail_mb = kRoomMb;
        waits(15, 100);
        CHECK(strike() && !marker());
        waits(6, 100);   // (2.1 s with room: the marker, its line saying what counted)
        CHECK(marker() && lines_with("for 2100 ms") == 1 && lines_with("the longest 100 ms") == 2 && lines_with("not counted") == 1);
    } else if (c == "edge") {
        // just under the reserve is short; at it, there is room
        avail_mb = kReserveMb - 1;
        waits(21, 100);
        CHECK(!marker() && !strike());
        avail_mb = kReserveMb;
        waits(21, 100);
        CHECK(marker());
    } else if (c == "struck") {
        // the session before this one left a strike: short waits past kStrikeMs still leave nothing
        struck_last_session = true;
        avail_mb = kShortMb;
        waits(10, 100);
        CHECK(!marker());
        avail_mb = kRoomMb;
        waits(6, 100);
        CHECK(marker());
    } else {
        CHECK(!"a known case");
    }
    std::printf("load_wait_pressure %s: ok\n", c.c_str());
    return 0;
}
