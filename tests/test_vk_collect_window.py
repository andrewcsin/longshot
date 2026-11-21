"""A submit's capture never misses a page the replay's collection is marking again (gpu/vk/vk_memory.cpp).

memory_collect_written (the render thread, at each submit's memory work) takes every page's write mark
(host->collect_written), then marks the pages in the captured ranges again, for the next capture to take as they are
then. capture_scan (the game's thread, a submit's capture) takes the marks in the captured ranges. A capture that
scanned after the collection had taken a page's mark and before it marked the page again found the page unmarked: it
was in that capture neither, and the work the capture was taken for read an older capture's copy of it (Kokiri Forest's
ground mist gone for a frame, with the render thread replaying jobs as they come: a third of the captures came in that
window).

The fixture runs the two on two threads with stand-ins for the host's marks, and lets the capture in at each end of the
collection's window: just after the collection took the marks, and as it is about to mark the captured page again. The
collection stays there until the capture has scanned or waits for it (collect_mu's stand-in notes a capture that finds
it held), so neither run depends on timing. Each time the capture must hold the captured page written before it began
and leave its mark cleared; the page outside the captured ranges is stamped by the collection and not captured (those two
runs with RX_VK_COLLECT_ONCE=0: the full scan). A third run has the collection read only outside the captured ranges
(RX_VK_COLLECT_ONCE unset or =1, MkwVkHost collect_written_outside):
the same, the captured page's mark left to the capture, untouched by the collection throughout (no put-back, no full
scan: each callback counted).

Then, without the capture's thread: a range the captures lose while the outside scan runs (a pool that left their list) is
scanned again at once, its page stamped by this collection and its mark cleared, as main's full scan does; with
RX_VK_LOG_EARLY_CHECK the full scan is used; and the switch's real selection (collect_once_on, cut from the source, in fresh
processes with RX_VK_COLLECT_ONCE unset or =1, and =0): a host of version 42 with the callback scans outside, =0, a host
without the callback or of version 41 and a collection before any capture (no captured range) scan every range, and the
host refusing the list falls back to the full scan.

python -I -B tests/test_vk_collect_window.py [--cxx <C++ compiler>]   (default: CXX, else clang++, g++ or c++)
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block
from compiler_command import compiler_command

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "gpu/vk/compat/longshot_env.h"
[[noreturn]] void fail(int line, const char* what) {   // (_Exit: the other thread may still be waiting)
    std::fprintf(stderr, "FAIL:%d %s\n", line, what);
    std::fflush(nullptr);
    std::_Exit(1);
}
#define CHECK(x) do { if (!(x)) fail(__LINE__, #x); } while (0)
constexpr uint64_t kPageShift = 12;
constexpr uint64_t kTestPages = 64;
// (stand-ins for the host: guest memory, one write mark a page, taken and set as host/rx_backend.c's collect_in and
// host/hos_mem.c's hos_mark_written do)
uint8_t guest_mem[kTestPages << kPageShift];
uint8_t marks[kTestPages];
// (where in the collection's window the capture comes: just after the marks were taken, or as the captured page is
// about to be marked again)
enum Enter { kAfterTake, kAtRemark, kNoCapture };
Enter enter = kAfterTake;
std::mutex step_mu;
std::condition_variable step_cv;
int step = 0;                 // (1: the collection is inside its window, the capture may scan; 2: it has scanned)
bool capture_waits = false;   // (the capture found collect_mu held while the collection was inside its window)
void hold_window() {          // (the collection: let the capture in, and go on once it has scanned or waits for us)
    std::unique_lock lk(step_mu);
    step = 1;
    step_cv.notify_all();
    CHECK(step_cv.wait_for(lk, std::chrono::seconds(20), [] { return step == 2 || capture_waits; }));
}
// (vk_memory.cpp's collect_mu, with a lock() that says when it finds the mutex held inside the window)
struct ProbeMutex {
    std::mutex m;
    void lock() {
        if (m.try_lock()) return;
        {
            std::lock_guard lk(step_mu);
            if (step == 1) capture_waits = true;
        }
        step_cv.notify_all();
        m.lock();
    }
    void unlock() { m.unlock(); }
};
ProbeMutex collect_mu;
int64_t take_marks(uint64_t p0, uint64_t p1, uint32_t** pages) {
    uint32_t* out = (uint32_t*)std::malloc(kTestPages * sizeof(uint32_t));
    int64_t n = 0;
    for (uint64_t p = p0; p < p1 && p < kTestPages; p++)
        if (__atomic_exchange_n(&marks[p], 0, __ATOMIC_ACQ_REL)) out[n++] = (uint32_t)p;
    *pages = out;
    return n;
}
using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;
// (the captures' ranges as capture_ranges_merged gives them, with their version)
const Ranges captured{{8 << kPageShift, 16 << kPageShift}};   // (pages 8-15)
Ranges owned = captured;
uint64_t owned_version = 1;
bool lose_in_scan = false;    // (the outside scan: the captures lose pages 12-15 while it runs)
bool refuse = false;          // (the host refuses the outside list)
struct Calls { int full, outside, in, remark; } calls;
int64_t host_collect_written(uint32_t** pages) {
    calls.full++;
    const int64_t n = take_marks(0, kTestPages, pages);
    if (enter == kAfterTake) hold_window();   // (every mark taken, none set again yet)
    return n;
}
// (MkwVkHost collect_written_outside: every page but the whole pages of the ranges given)
int64_t host_collect_written_outside(const uint64_t (*skip)[2], int nskip, uint32_t** pages) {
    calls.outside++;
    *pages = nullptr;
    if (refuse) return -1;
    CHECK(nskip == 1 && skip[0][0] == captured[0].first && skip[0][1] == captured[0].second);
    uint32_t *below = nullptr, *above = nullptr;
    int64_t k = take_marks(0, skip[0][0] >> kPageShift, &below);
    const int64_t m = take_marks(skip[0][1] >> kPageShift, kTestPages, &above);
    for (int64_t i = 0; i < m; i++) below[k++] = above[i];
    std::free(above);
    *pages = below;
    if (enter == kAfterTake) hold_window();   // (every mark it reads taken)
    if (lose_in_scan) owned = {{8 << kPageShift, 12 << kPageShift}}, owned_version = 2;
    return k;
}
int64_t host_collect_written_in(const uint64_t (*ranges)[2], int n, uint32_t** pages) {
    calls.in++;
    CHECK(n == 1);
    return take_marks(ranges[0][0] >> kPageShift, (ranges[0][1] + 4095) >> kPageShift, pages);
}
uint8_t* host_gpu_ptr(uint64_t gpu, uint64_t* avail) {
    if (gpu >= sizeof guest_mem) return nullptr;
    *avail = sizeof guest_mem - gpu;
    return guest_mem + gpu;
}
void host_mark_written(const void* p, uint64_t n) {
    calls.remark++;
    if (enter == kAtRemark) hold_window();    // (the captured page's mark not set again yet)
    const uint64_t a = (uint64_t)((const uint8_t*)p - guest_mem);
    for (uint64_t q = a >> kPageShift; q <= (a + n - 1) >> kPageShift && q < kTestPages; q++)
        __atomic_store_n(&marks[q], 1, __ATOMIC_RELEASE);
}
void host_free_pages(uint32_t* pages) { std::free(pages); }
struct Host {
    uint32_t version;
    uint8_t* (*gpu_ptr)(uint64_t gpu, uint64_t* avail);
    int64_t (*collect_written)(uint32_t** pages);
    void (*free_pages)(uint32_t* pages);
    void (*mark_written)(const void* p, uint64_t n);
    int64_t (*collect_written_in)(const uint64_t (*ranges)[2], int n, uint32_t** pages);
    int64_t (*collect_written_outside)(const uint64_t (*skip)[2], int nskip, uint32_t** pages);
};
Host host_fns{42, host_gpu_ptr, host_collect_written, host_free_pages, host_mark_written, host_collect_written_in,
              host_collect_written_outside};
const Host* host = &host_fns;
enum { MKWVK_COLLECT_SKIP_MAX = 1 << 20 };
// (stand-ins for the rest of vk_memory.cpp the two functions use)
uint32_t gen_now = 1;
uint64_t pages_collected = 0;
uint32_t stamped[kTestPages];
void stamp_page(uint64_t p, uint32_t g) {
    if (p < kTestPages) stamped[p] = g;
}
const Ranges& capture_ranges_merged(uint64_t* version = nullptr) {
    static Ranges copy;   // (the caller's reference, as the source's thread_local list: changed by the next call)
    copy = owned;
    if (version) *version = owned_version;
    return copy;
}
void logf(const char*, ...) {}
@ONCE@
bool collect_ahead_on() { return false; }   // (RX_VK_COLLECT_AHEAD off: tests/test_collect_ahead.py)
@LESS@
@HOSTRANGES@;
@SKIPLIST@;
const SkipList& collect_skip_ranges(const Ranges& o, uint64_t) {   // (no pool with a write-back shadow: every range left out)
    static SkipList s;
    s.ranges = o;
    s.host.assign(o);
    return s;
}
@LOST@
@WALK@
constexpr uint64_t kPages = 1ull << 27;   // (vk_memory.cpp's page count: kPutBack's room)
@CSCAN@;
constexpr uint32_t kPutBack = 1u << 31;
static_assert(kPages <= kPutBack, "a page number has no room for kPutBack");   // (as vk_memory.cpp)
@RESCAN@
@PUTBACK@
void cap_view_bump() {}
int64_t shadow_told = 0;   // (pages shadow_written_collected was told of)
void shadow_written_collected(const uint32_t*, int64_t n) { shadow_told += n; }
bool ec_on = false;   // (RX_VK_LOG_EARLY_CHECK)
int ec_full = 0;
uint32_t early_check_collect_begin() { return ec_on ? 7 : 0; }
void early_check_cpu_pages(const uint32_t*, int64_t, bool full, uint32_t gen) { CHECK(full && gen == 7); ec_full++; }
@COLLECT_SCAN@
bool collect_ahead_take(CollectScan&) { return false; }   // (RX_VK_COLLECT_AHEAD off)
void collect_found_note(const CollectScan&) {}             // (the log line's counts)
void collect_outside_report(int64_t) {}
@COUNTS@;
CollectCounts collect_counts;
@COLLECT@
@SCAN@
void reset(Enter e) {
    enter = e;
    step = 0;
    capture_waits = false;
    gen_now = 1;
    calls = {};
    owned = captured, owned_version = 1, lose_in_scan = false, refuse = false, ec_on = false, ec_full = 0, shadow_told = 0;
    std::fill(std::begin(marks), std::end(marks), 0);
    std::fill(std::begin(stamped), std::end(stamped), 0);
}
void run(Enter e, const char* when) {
    reset(e);
    marks[9] = 1;    // (the CPU wrote page 9, in the captured ranges, and page 20, outside them, before the submit)
    marks[20] = 1;
    std::vector<uint32_t> got;
    std::thread capture([&got] {   // (the game's thread: the submit's capture, while the collection is in its window)
        {
            std::unique_lock lk(step_mu);
            CHECK(step_cv.wait_for(lk, std::chrono::seconds(20), [] { return step >= 1; }));
        }
        uint32_t* pages = nullptr;
        const int64_t n = capture_scan(captured, &pages);
        if (n > 0) got.assign(pages, pages + n);
        if (pages) host_free_pages(pages);
        std::lock_guard lk(step_mu);
        step = 2;
        step_cv.notify_all();
    });
    memory_collect_written();   // (the render thread)
    {
        std::lock_guard lk(step_mu);
        CHECK(step >= 1);   // (the collection came to the point the capture is let in at)
    }
    capture.join();
    const bool has9 = std::find(got.begin(), got.end(), 9u) != got.end();
    std::printf("a capture %s %s; it took %zu pages%s, page 9's mark %s\n", when,
                capture_waits ? "waited for the collection" : "scanned at once", got.size(),
                has9 ? ", page 9 among them" : ", not page 9", marks[9] ? "set (for the next capture)" : "cleared");
    CHECK(has9);                                                  // (written before the capture began: in it)
    CHECK(!marks[9]);                                             // (taken once, by this capture)
    CHECK(std::find(got.begin(), got.end(), 20u) == got.end());   // (outside the captured ranges)
    CHECK(stamped[20] == gen_now && gen_now == 2);                // (the collection's own page, stamped)
    CHECK(!marks[20] && stamped[9] == 0);
}
// (RX_VK_COLLECT_ONCE unset or =1 in this process's environment: the switch's own reading, once)
void run_outside() {
    run(kAfterTake, "just after the collection outside the captured ranges took the marks");
    // (each callback counted: one outside scan, no full scan, no scan of ranges but the capture's own (capture_scan), page
    // 9's mark never set again by it)
    CHECK(calls.outside == 1 && calls.full == 0 && calls.in == 1 && calls.remark == 0);
    // (a range the captures lose while the host scans: scanned again at once, its page stamped now, as the full scan's
    // put-back, which reads the list after the scan, leaves it to this collection)
    reset(kNoCapture);
    marks[13] = 1, marks[9] = 1, marks[20] = 1;
    lose_in_scan = true;
    memory_collect_written();
    CHECK(calls.outside == 1 && calls.in == 1 && calls.full == 0);
    CHECK(stamped[13] == 2 && !marks[13]);    // (lost by the captures: this collection's)
    CHECK(stamped[9] == 0 && marks[9]);       // (still the captures': left to the next capture, its mark as it was)
    CHECK(stamped[20] == 2 && !marks[20]);
    CHECK(calls.remark == 0 && shadow_told == 2);
    // (the captures' ranges unchanged: no second scan)
    reset(kNoCapture);
    marks[13] = 1;
    memory_collect_written();
    CHECK(calls.outside == 1 && calls.in == 0 && marks[13] && stamped[13] == 0);
    // (RX_VK_LOG_EARLY_CHECK: the full scan, its intervals close on full collections)
    reset(kNoCapture);
    ec_on = true;
    marks[13] = 1;
    memory_collect_written();
    CHECK(calls.full == 1 && calls.outside == 0 && ec_full == 1 && calls.remark == 1 && marks[13] && stamped[13] == 0);
    // (the host refuses the list: no mark read by it, then the full scan)
    reset(kNoCapture);
    refuse = true;
    marks[13] = 1, marks[20] = 1;
    memory_collect_written();
    CHECK(calls.outside == 1 && calls.full == 1 && stamped[20] == 2 && marks[13] && stamped[13] == 0);
    // (no capture made yet: no captured range, the full scan)
    reset(kNoCapture);
    owned.clear();
    marks[13] = 1;
    memory_collect_written();
    CHECK(calls.full == 1 && calls.outside == 0 && stamped[13] == 2);
    std::printf("PASS: outside scan: no put-back and no full scan; a range lost during the scan scanned again and stamped; the "
                "full scan with the early-read check, a refused list and no capture yet\n");
}
// (a host that cannot: every collection the full scan, RX_VK_COLLECT_ONCE=1 or not)
void run_full_only(const char* why) {
    reset(kNoCapture);
    marks[9] = 1, marks[20] = 1;
    memory_collect_written();
    CHECK(calls.full == 1 && calls.outside == 0 && stamped[20] == 2 && stamped[9] == 0 && marks[9] && calls.remark == 1);
    std::printf("PASS: %s: the full scan\n", why);
}
int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "";
    if (!std::strcmp(mode, "window")) {
        run(kAfterTake, "just after the collection took the marks");
        run(kAtRemark, "as the collection marked the captured page again");
        CHECK(calls.full == 1 && calls.outside == 0);
        std::printf("PASS: the capture holds the page the collection was marking again, at both ends of the window\n");
        return 0;
    }
    if (!std::strcmp(mode, "outside")) run_outside();
    else if (!std::strcmp(mode, "no-callback")) host_fns.collect_written_outside = nullptr, run_full_only("a host without collect_written_outside");
    else if (!std::strcmp(mode, "version-41")) host_fns.version = 41, run_full_only("a host of version 41");
    else if (!std::strcmp(mode, "off")) run_full_only("RX_VK_COLLECT_ONCE off");
    else fail(__LINE__, "mode");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    cxx = [a.cxx] if a.cxx else compiler_command("CXX", "clang++", "g++", "c++")
    source = (ROOT / "gpu" / "vk" / "vk_memory.cpp").read_text(encoding="utf-8")
    where = "gpu/vk/vk_memory.cpp"
    cuts = {
        "@WALK@": block(source, "struct RangeWalk {", where) + ";",
        "@COLLECT@": block(source, "void memory_collect_written() {", where),
        "@SCAN@": block(source, "int64_t capture_scan(", where),
        "@ONCE@": block(source, "bool collect_once_on() {", where),
        "@LESS@": block(source, "void ranges_less(", where),
        "@HOSTRANGES@": block(source, "struct HostRanges {", where),
        "@SKIPLIST@": block(source, "struct SkipList {", where),
        "@LOST@": block(source, "int64_t collect_lost_ranges(", where),
        "@COUNTS@": block(source, "struct CollectCounts {", where),
        # (the collection's scan and its result: collect_scan, which memory_collect_written runs under collect_mu)
        "@CSCAN@": block(source, "struct CollectScan {", where),
        "@RESCAN@": block(source, "void collect_rescan(", where),
        "@PUTBACK@": block(source, "void collect_put_back(", where),
        "@COLLECT_SCAN@": block(source, "CollectScan collect_scan(bool ahead) {", where),
    }
    with tempfile.TemporaryDirectory(prefix="vk-collect-window-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        fixture = FIXTURE
        for key, cut in cuts.items():
            fixture = fixture.replace(key, cut)
        cpp.write_text(fixture, encoding="utf-8")
        cmd = cxx + ["-std=c++20", "-O2", "-pthread", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), str(cpp), "-o", str(exe)]
        subprocess.run(cmd, check=True)
        base = {k: v for k, v in os.environ.items() if k.upper() != "RX_VK_COLLECT_ONCE"}
        for mode, value in (("window", "0"), ("off", "0"), ("outside", None), ("outside", "1"), ("no-callback", "1"),
                            ("version-41", "1")):
            env = dict(base)
            if value is not None:
                env["RX_VK_COLLECT_ONCE"] = value
            subprocess.run([str(exe), mode], check=True, timeout=60, env=env)


if __name__ == "__main__":
    main()
