"""The load default against longshot_load_start.txt on a small-RAM PC: gpu/vk/vk_programs.cpp's programs_load_decide, cut out
of the real source and run with stand-ins for the PC's RAM, the marker's folder and the log (no game or GPU).

A session whose loads found over 500 listed pipelines in no cache writes the marker (marker_write_lacked), which a settings
change is enough for. Followed, it takes every later start to start mode: every listed program before the title, 26 GB of
private memory on a 16 GB Arc A750 PC, where the window then stayed on "Starting the game", until the folder was prepared
again; a 16 GB laptop (RTX 3060, CachyOS) ran out of memory before the title on the waits' marker (marker_write: loads at
create that wait seconds). Checked here: the lacked marker is not followed where the RAM has no room for start (ram_budget.h: 16 GB, 20 GB, 24 GB
with no start measured) and is followed with room (32 GB) or where the RAM is not known; the waits' marker (an RX 580 with
16 GB, where start makes the game playable) is followed once with no start measured, and that start leaves its mark
(longshot_load_start_cost.txt): one that died is create from then on, one measured is followed where it fits; no marker
is create; RX_VK_LOAD wins over all of them.

Run: python -I tests/test_load_marker_small_ram.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

# (the stand-ins: what programs_load_decide reads besides load_default.h. ram_total_mb is the PC's RAM. The renderer takes
# a host of its own API version only, so no host stand-in: there is no version rule to play a part)
PRELUDE = r"""
#include "load_default.h"
#include "setting_text.h"
using mkwvk::setting_word;
#include <cstdlib>
#include <cstring>
// (the program_load setting as the game sets it from RX_VK_LOAD: create its Create (1), start its Start (2), else Auto)
struct { int program_load = 0; } g_settings;
static const auto& settings_start() {
    const char* e = std::getenv("RX_VK_LOAD");
    g_settings.program_load = e && !std::strcmp(e, "create") ? 1 : e && !std::strcmp(e, "start") ? 2 : 0;
    return g_settings;
}
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

static std::string g_marker;
static uint32_t g_ram_mb;
static std::string g_log;
std::string load_fallback_path() { return g_marker; }
uint32_t ram_total_mb() { return g_ram_mb; }
bool env_on(const char* name) { const char* v = std::getenv(name); return v && *v && *v != '0'; }
void logf(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "%s\n", line);
    g_log += line;
    g_log += '\n';
}
std::atomic<int> load_mode{-1};
std::atomic<bool> struck_last_session{false};
static uint32_t start_room_mb = 0;   // (vk_programs.cpp: programs_start_over's room, for a start the marker took)
static bool start_by_marker = false;
static std::atomic<bool> start_open{false};   // (vk_programs.cpp: programs_start_closed's)
static uint32_t start_cost_found = load_default::kCostNone;
bool precompile_wanted() { return true; }
bool programs_load_at_create() { return true; }
struct { std::atomic<long long> load_pipes_cold{0}, load_computes_cold{0}; } census;
"""

MAIN = r"""
#define CHECK(c, why) do { if (!(c)) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); } } while (0)
// (cost: what longshot_load_start_cost.txt holds, -1 no file)
static bool start_with(const char* marker, uint32_t ram_mb, const char* env, long cost = -1) {
    std::remove(g_marker.c_str());
    const std::string cost_path = load_default::start_cost_path(g_marker);
    std::remove(cost_path.c_str());
    if (cost >= 0) load_default::start_cost_write(cost_path, (uint32_t)cost);
    if (marker && !std::strcmp(marker, "lacked")) load_default::marker_write_lacked(g_marker, 502);
    if (marker && !std::strcmp(marker, "waits")) load_default::marker_write(g_marker, 1300, 2600);
    g_ram_mb = ram_mb;
    g_log.clear();
    if (env) setenv_portable("RX_VK_LOAD", env); else unsetenv_portable("RX_VK_LOAD");
    programs_load_decide(true);
    return load_mode.load() == 1;   // (create)
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    g_marker = std::string(argv[1]) + "/longshot_load_start.txt";
    unsetenv_portable("RX_VK_PROGRAM_CACHE_ZSTD");
    CHECK(start_with(nullptr, 16279, nullptr), "no marker: not create");
    // the bug: a settings change's marker on a 16 GB PC took every later start to start mode
    CHECK(start_with("lacked", 16279, nullptr),
          "a marker left by loads that found listed pipelines in no cache took a 16 GB PC's start to start mode");
    CHECK(g_log.find("not followed: 16279 MB of RAM") != std::string::npos, "the marker not followed, and not logged");
    CHECK(start_with("lacked", 8192, nullptr), "the same on 8 GB");
    CHECK(start_with("lacked", 20480, nullptr), "the same on 20 GB");
    CHECK(start_with("lacked", 24576, nullptr), "the same on 24 GB, with no start measured");
    // with room for start, or with the RAM not known, it is followed as before
    CHECK(!start_with("lacked", 32768, nullptr), "the lacked marker not followed on 32 GB");
    CHECK(g_log.find("not followed") == std::string::npos, "the lacked marker followed, but logged as not followed");
    CHECK(!start_with("lacked", 0, nullptr), "the lacked marker not followed where the RAM is not known");
    // ... and with what this PC's own start took: 900 MB fits 16 GB, the RTX 5080's 11.7 GB fits 32 GB and not 24
    CHECK(!start_with("lacked", 16384, nullptr, 900), "a small measured start not followed on 16 GB");
    CHECK(start_with("lacked", 24576, nullptr, 11700), "an 11.7 GB start followed on 24 GB");
    CHECK(g_log.find("11700 MB at this install's last such start") != std::string::npos, "the measured start not logged");
    CHECK(!start_with("lacked", 32768, nullptr, 11700), "an 11.7 GB start not followed on 32 GB");
    // the waits' marker with no start measured: followed once, which says so first
    CHECK(!start_with("waits", 16384, nullptr), "the waits' marker not followed on 16 GB with no start measured");
    CHECK(load_default::start_cost_read(load_default::start_cost_path(g_marker)) == load_default::kCostDied,
          "a start the marker took left no mark before it began");
    // ... and its loads are braked at the RAM's room (programs_start_over): 16384 - 15360 MB
    CHECK(start_by_marker && start_room_mb == 1024, "a start the marker took is not braked at the RAM's room");
    // closed in order before the title (the review of #3370): not a start that died; no cost found at its start, none after
    programs_start_closed();
    CHECK(load_default::start_cost_read(load_default::start_cost_path(g_marker)) == load_default::kCostNone,
          "a start closed before the title left the mark of one that died");
    CHECK(!start_with("waits", 16384, nullptr), "the waits' marker not followed again after a start closed before the title");
    // ... and with a cost found at its start, that cost again
    CHECK(!start_with("waits", 16384, nullptr, 900), "a small measured start not followed on 16 GB");
    programs_start_closed();
    CHECK(load_default::start_cost_read(load_default::start_cost_path(g_marker)) == 900,
          "a start closed before the title did not put back the cost found at its start");
    programs_start_closed();   // (once: a second close changes nothing)
    CHECK(load_default::start_cost_read(load_default::start_cost_path(g_marker)) == 900, "a second close changed the cost");
    CHECK(!start_with("waits", 16384, nullptr), "the waits' marker with no start measured");
    // that start died before the title (a 16 GB laptop ran out of memory): the next is create, and says why
    CHECK(start_with("waits", 16384, nullptr, 0), "the waits' marker followed again after a start that died");
    CHECK(g_log.find("did not reach the title") != std::string::npos, "the start that died not logged");
    CHECK(start_with("waits", 65536, nullptr, 0), "the waits' marker followed after a start that died, on 64 GB");
    // measured: where it fits
    CHECK(!start_with("waits", 16384, nullptr, 900), "a small measured start not followed on 16 GB");
    CHECK(start_with("waits", 16384, nullptr, 11700), "an 11.7 GB start followed on 16 GB");
    CHECK(!start_with("waits", 65536, nullptr), "the waits' marker not followed on 64 GB");
    // the switch's start leaves no mark of its own
    CHECK(!start_with(nullptr, 16384, "start") &&
              load_default::start_cost_read(load_default::start_cost_path(g_marker)) == load_default::kCostNone,
          "RX_VK_LOAD=start marked as a start the marker took");
    // the switch wins over both
    CHECK(!start_with("lacked", 16279, "start"), "RX_VK_LOAD=start lost to the RAM rule");
    CHECK(g_log.find("not followed") == std::string::npos, "RX_VK_LOAD=start, yet the marker logged as not followed");
    CHECK(start_with("waits", 16384, "create"), "RX_VK_LOAD=create lost to the waits' marker");
    std::remove(load_default::start_cost_path(g_marker).c_str());
    // Both writers use the real file: waits must win regardless of their order.
    std::remove(g_marker.c_str());
    census.load_pipes_cold = 501;
    programs_frames_note();
    CHECK(load_default::marker_kind(g_marker) == load_default::Marker::kLacked, "lacked marker not written");
    load_wait_note(3000LL * 1000000LL);
    CHECK(load_default::marker_kind(g_marker) == load_default::Marker::kWaits, "waits did not replace lacked");
    CHECK(load_default::marker_counts(load_default::marker_kind(g_marker), 32768), "waits not followed on 32 GB");
    std::remove(g_marker.c_str());
    wait_marked = false; lacked_marked = false; wait_long_ns = 0; wait_worst_ns = 0;
    load_wait_note(3000LL * 1000000LL);
    programs_frames_note();
    CHECK(load_default::marker_kind(g_marker) == load_default::Marker::kWaits, "lacked replaced waits");
    std::remove(g_marker.c_str());
    std::printf("load marker on small RAM: ok\n");
    return 0;
}
"""

PORTABLE_ENV = r"""
#include <cstring>
#ifdef _WIN32
static void setenv_portable(const char* k, const char* v) { _putenv_s(k, v); }
static void unsetenv_portable(const char* k) { _putenv_s(k, ""); }
#else
static void setenv_portable(const char* k, const char* v) { setenv(k, v, 1); }
static void unsetenv_portable(const char* k) { unsetenv(k); }
#endif
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    progs = (ROOT / "gpu/vk/vk_programs.cpp").read_text(encoding="utf-8")
    decide = block(progs, "void programs_load_decide(bool native_mesh) {")
    state = between(progs, "std::atomic<int64_t> wait_worst_ns", "void load_wait_note(int64_t ns) {")
    wait = block(progs, "void load_wait_note(int64_t ns) {")
    # (the lacked marker's log line says what the next start does on this PC's RAM, not start mode on every PC)
    note = block(progs, "void programs_frames_note() {")
    closed = block(progs, "void programs_start_closed() {")
    main_src = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    if "programs_start_closed();" not in block(main_src, "void mkwvk_close_asked(void) {"):
        raise SystemExit("mkwvk_close_asked does not tell a start closed before the title from one that died")
    if "marker_counts(load_default::Marker::kLacked, ram_total_mb())" not in note:
        raise SystemExit("programs_frames_note tells every PC its next start loads every listed program before the title")
    with tempfile.TemporaryDirectory(prefix="load-marker-ram-") as tmp:
        src = Path(tmp) / "decide.cpp"
        src.write_text(PRELUDE + PORTABLE_ENV + decide + "\n" + closed + "\n" + state + wait + "\n" + note + "\n" + MAIN, encoding="utf-8")
        exe = Path(tmp) / "decide"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-D_CRT_SECURE_NO_WARNINGS", "-I", str(ROOT / "gpu/vk"), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe), tmp], check=True, timeout=60)


if __name__ == "__main__":
    main()
