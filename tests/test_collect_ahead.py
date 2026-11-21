"""The collection's scan started ahead (gpu/vk/vk_memory.cpp, RX_VK_COLLECT_AHEAD=1) hands its pages to the collection.

The scan's thread and its handover (CollectAhead, collect_ahead_main, collect_ahead_start, collect_ahead_take), the scan
(collect_scan, collect_skip_ranges, collect_rescan, collect_put_back) and the collection that takes it
(memory_capture_submit_collecting, memory_collect_written) are cut out of the source and run against a host of the test's
own (a mark per page, each callback counted), with RX_VK_COLLECT_ONCE=1 and RX_VK_COLLECT_AHEAD=1 set for the fixture's
process; the capture is a stand-in that starts the scan where capture_make does (after its own scan, when armed). Checked:
- the scan run ahead leaves out the captures' ranges and every pool with a write-back shadow; the collection takes its pages
  once (the next collection scans itself), scans the shadowed pools itself: a CPU write to one after the scan ahead is done
  and before the collection is found by that collection and told to the shadows (review 64443 L3);
- a range the captures stop owning between the scan ahead and the collection is scanned again by the collection, its page
  stamped then (L2);
- RX_VK_LOG_EARLY_CHECK: nothing is armed, the collection makes the full scan (L4);
- the wait for the scan is on ahead.ready under its mutex, bounded (L11); the real consumer is what takes the result (L12);
- stop_and_join ends and joins the thread; a start after it asks nothing, and the collection scans itself (L9);
- writer threads marking pages while 3,000 submits come, some armed: every write stamped once, a submit's own write always
  in its collection.
The source checks that capture_make starts it only after its own scan, and that only the submitting thread's submit with
the replay on it arms it. RX_VK_COLLECT_AHEAD is read as the source reads it (on unless 0, off or empty), in fresh
processes.

python -I -B tests/test_collect_ahead.py [--cxx <C++ compiler>]   (default: CXX, else clang++, g++ or c++)
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
import srccut   # noqa: E402
from compiler_command import compiler_command   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include "gpu/vk/compat/longshot_env.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::fflush(stderr); std::_Exit(1); } } while (0)
static void logf(const char*, ...) {}
static int GetCurrentThread() { return 0; }
static void SetThreadDescription(int, const wchar_t*) {}
constexpr uint64_t kPageShift = 12;
constexpr int kTestPages = 4096;
using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;
// (the host: a write mark a page, taken with an exchange as host/rx_backend.c's collect_in does; each callback counted)
std::atomic<uint8_t> marks[kTestPages];
std::atomic<int> c_full{0}, c_outside{0}, c_in{0};
uint32_t* take(const Ranges& ranges, int64_t* n) {
    uint32_t* out = (uint32_t*)std::malloc(sizeof(uint32_t) * kTestPages);
    *n = 0;
    for (const auto& r : ranges)
        for (uint64_t p = r.first >> kPageShift; p < (r.second + 4095) >> kPageShift && p < (uint64_t)kTestPages; p++)
            if (marks[p].load(std::memory_order_relaxed) && marks[p].exchange(0, std::memory_order_acquire)) out[(*n)++] = (uint32_t)p;
    return out;
}
int64_t h_full(uint32_t** pages) {
    c_full++;
    int64_t n;
    *pages = take({{0, (uint64_t)kTestPages << kPageShift}}, &n);
    return n;
}
int64_t h_in(const uint64_t (*r)[2], int k, uint32_t** pages) {
    c_in++;
    Ranges rs;
    for (int i = 0; i < k; i++) rs.push_back({r[i][0], r[i][1]});
    int64_t n;
    *pages = take(rs, &n);
    return n;
}
int64_t h_outside(const uint64_t (*skip)[2], int k, uint32_t** pages) {   // (every page but the whole pages of skip)
    c_outside++;
    Ranges rs;
    uint64_t at = 0;
    for (int i = 0; i < k; i++) {
        const uint64_t a = (skip[i][0] + 4095) & ~4095ull, b = skip[i][1] & ~4095ull;
        if (a > at) rs.push_back({at, a});
        if (b > at) at = b;
    }
    rs.push_back({at, (uint64_t)kTestPages << kPageShift});
    int64_t n;
    *pages = take(rs, &n);
    return n;
}
constexpr uintptr_t kTokenBase = 0x100000000ull;   // (gpu_ptr's answer: an address naming the page, never read; h_mark reads it back)
uint8_t* h_gpu_ptr(uint64_t gpu, uint64_t* avail) {
    *avail = 4096;
    return reinterpret_cast<uint8_t*>(kTokenBase + gpu);
}
void h_mark(const void* p, uint64_t) {
    marks[(reinterpret_cast<uintptr_t>(p) - kTokenBase) >> kPageShift].store(1, std::memory_order_release);
}
void h_free(uint32_t* p) { std::free(p); }
struct Host {
    uint32_t version;
    uint8_t* (*gpu_ptr)(uint64_t, uint64_t*);
    int64_t (*collect_written)(uint32_t**);
    void (*free_pages)(uint32_t*);
    void (*mark_written)(const void*, uint64_t);
    int64_t (*collect_written_in)(const uint64_t (*)[2], int, uint32_t**);
    int64_t (*collect_written_outside)(const uint64_t (*)[2], int, uint32_t**);
} host_fns{42, h_gpu_ptr, h_full, h_free, h_mark, h_in, h_outside}, *host = &host_fns;
enum { MKWVK_COLLECT_SKIP_MAX = 1 << 20 };
// (vk_memory.cpp's state the cut code reads)
struct Pool {
    uint64_t lo = 0, hi = 0;
    bool shadow = false;
};
std::mutex pools_mu, collect_mu;
std::map<uint64_t, Pool> imported;
std::atomic<uint64_t> shadow_ver{1};
Ranges owned;   // (the captures' ranges, as capture_ranges_merged gives them)
std::atomic<uint64_t> owned_version{1};
std::mutex owned_mu;
const Ranges& capture_ranges_merged(uint64_t* version = nullptr) {
    static thread_local Ranges copy;
    std::lock_guard lk(owned_mu);
    copy = owned;
    if (version) *version = owned.empty() ? 0 : owned_version.load();
    return copy;
}
uint32_t gen_now = 1;
uint64_t pages_collected = 0;
std::vector<int64_t> stamps(kTestPages);
std::vector<uint32_t> stamped_last;   // (the pages the last collection stamped)
void stamp_page(uint64_t p, uint64_t) {
    stamps[p]++;
    stamped_last.push_back((uint32_t)p);
}
void cap_view_bump() {}
std::vector<uint32_t> told;   // (the pages the shadows were told of, the last collection)
void shadow_written_collected(const uint32_t* p, int64_t n) { told.insert(told.end(), p, p + n); }
bool ec_on = false;   // (RX_VK_LOG_EARLY_CHECK)
uint32_t early_check_collect_begin() { return ec_on ? 7 : 0; }
bool early_check_collecting() { return ec_on; }
void early_check_cpu_pages(const uint32_t*, int64_t, bool full, uint32_t) { CHECK(full); }
constexpr uint64_t kPages = 1ull << 27;
@CUT@
void collect_found_note(const CollectScan&) {}   // (the log line's counts: not read here)
void collect_outside_report(int64_t) {}
@COUNTS@;
CollectCounts collect_counts;
} // namespace
void memory_capture_submit() {   // (capture_make's stand-in: its own scan, then the collection's started when armed)
    if (ahead_armed) collect_ahead_start(), ahead_armed = false;
}
@ARM@
@COLLECT@
// (the scan asked for is done: ahead.ready under its mutex, a bounded wait)
void wait_ready() {
    std::unique_lock lk(ahead.mu);
    CHECK(ahead.cv.wait_for(lk, std::chrono::seconds(20), [] { return ahead.ready; }));
}
void begin() {
    for (auto& m : marks) m.store(0);
    stamped_last.clear(), told.clear();
    c_full = c_outside = c_in = 0;
}
bool has(const std::vector<uint32_t>& v, uint32_t p) { return std::find(v.begin(), v.end(), p) != v.end(); }
int main() {
    CHECK(collect_ahead_on() && collect_once_on());
    owned = {{8ull << kPageShift, 16ull << kPageShift}};   // (pages 8-15: the captures')
    Pool sh;
    sh.lo = 24ull << kPageShift, sh.hi = 28ull << kPageShift, sh.shadow = true;   // (pages 24-27: a pool with a write-back shadow)
    imported[sh.lo] = sh;
    {   // (the scan ahead: outside the captures' ranges and the shadowed pool; the collection takes it and scans that pool itself)
        begin();
        marks[20] = 1, marks[9] = 1, marks[25] = 1;
        memory_capture_submit_collecting();
        wait_ready();
        CHECK(c_outside == 1 && c_in == 0 && c_full == 0);
        CHECK(!marks[20] && marks[9] && marks[25]);   // (the scan ahead took page 20 only)
        marks[26] = 1;   // (a CPU write to the shadowed pool after the scan ahead and before the collection)
        memory_collect_written();
        CHECK(c_outside == 1 && c_in == 1 && c_full == 0);   // (its pages taken; the shadowed pool scanned by the collection)
        CHECK(has(stamped_last, 20) && has(stamped_last, 25) && has(stamped_last, 26) && !has(stamped_last, 9));
        CHECK(has(told, 25) && has(told, 26) && has(told, 20));   // (the shadows told of the write made after the scan ahead)
        CHECK(marks[9] && !marks[25] && !marks[26]);
        // (taken once: the next collection scans itself)
        begin();
        marks[21] = 1;
        memory_collect_written();
        CHECK(c_outside == 1 && c_in == 0 && has(stamped_last, 21));
    }
    {   // (a range the captures stop owning between the scan ahead and the collection: scanned again by the collection)
        begin();
        marks[13] = 1;
        memory_capture_submit_collecting();
        wait_ready();
        CHECK(marks[13]);   // (the captures' then: left out)
        {
            std::lock_guard lk(owned_mu);
            owned = {{8ull << kPageShift, 12ull << kPageShift}}, owned_version++;
        }
        memory_collect_written();
        CHECK(has(stamped_last, 13) && !marks[13] && c_in == 2);   // (the shadowed pool, and the range lost)
        std::lock_guard lk(owned_mu);
        owned = {{8ull << kPageShift, 16ull << kPageShift}}, owned_version++;
    }
    {   // (RX_VK_LOG_EARLY_CHECK: not armed; the collection's own full scan)
        begin();
        ec_on = true;
        marks[13] = 1, marks[20] = 1;
        memory_capture_submit_collecting();
        {
            std::lock_guard lk(ahead.mu);
            CHECK(!ahead.busy && !ahead.ready);
        }
        memory_collect_written();
        CHECK(c_full == 1 && c_outside == 0 && has(stamped_last, 20) && !has(stamped_last, 13) && marks[13]);
        ec_on = false;
    }
    {   // (writers marking pages 64 and up while submits come, some armed: every write stamped once)
        std::atomic<bool> stop{false};
        static std::atomic<int64_t> written[kTestPages];
        std::fill(stamps.begin(), stamps.end(), 0);
        begin();
        std::vector<std::thread> writers;
        for (int w = 0; w < 3; w++)
            writers.emplace_back([&, w] {
                uint64_t x = 0x9E3779B97F4A7C15ull * (w + 1);
                while (!stop.load(std::memory_order_relaxed)) {
                    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                    const uint32_t p = 64 + (uint32_t)(x % (kTestPages - 64));
                    if (!marks[p].exchange(1, std::memory_order_acq_rel)) written[p]++;
                }
            });
        for (int submit = 0; submit < 3000; submit++) {
            const uint32_t mine = 64 + (uint32_t)((submit * 37) % (kTestPages - 64));   // (the submitting thread's own write)
            if (!marks[mine].exchange(1, std::memory_order_acq_rel)) written[mine]++;
            stamped_last.clear();
            if (submit % 3 != 0) memory_capture_submit_collecting();   // (some submits with the scan ahead, some without)
            memory_collect_written();
            CHECK(has(stamped_last, mine));   // (its own write, before the submit: always in its collection)
        }
        stop = true;
        for (auto& t : writers) t.join();
        memory_collect_written();   // (the last marks)
        for (int p = 64; p < kTestPages; p++) CHECK(stamps[p] == written[p].load());
    }
    {   // (stopped: the thread ended and joined; a start asks nothing after it, and the collection scans itself)
        ahead.stop_and_join();
        CHECK(!ahead.worker.joinable());
        begin();
        marks[20] = 1;
        memory_capture_submit_collecting();
        {
            std::lock_guard lk(ahead.mu);
            CHECK(!ahead.busy && !ahead.ready);
        }
        memory_collect_written();
        CHECK(c_outside == 1 && has(stamped_last, 20));
    }
    std::printf("PASS: the scan ahead leaves the shadowed pools to the collection, hands its pages over once, is scanned again "
                "where the captures let go, is not armed with the early-read check, stops and joins; every write stamped once\n");
    return 0;
}
"""

SWITCH_MAIN = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/vk/compat/longshot_env.h"
static void logf(const char*, ...) {}
@FN@
int main(int, char** argv) {
    const long long first = (long long)(@CALL@);
#ifdef _WIN32
    _putenv_s(argv[1], argv[2]);
#else
    setenv(argv[1], argv[2], 1);
#endif
    const long long again = (long long)(@CALL@);   // (read once: the variable changed after the first read changes nothing)
    std::printf("%lld %lld\n", first, again);
    return 0;
}
"""
KILL_ON = ((None, 1), ("0", 0), ("1", 1), ("2", 1), ("off", 0))      # (unset: on; 0 or off: off; any other value: on)


def check_switch_read(cxx, source, marker, call, name, cases):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    fn = srccut.block((ROOT / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run(cxx + ["-std=c++20", "-I", str(ROOT), str(cpp), "-o", str(exe)], check=True)
        for value, want in cases:
            env = {k: v for k, v in os.environ.items() if k.upper() != name}
            if value is not None:
                env[name] = value
            for _ in range(2):
                out = subprocess.run([str(exe), name, "0" if want else "1"], env=env, capture_output=True, text=True,
                                     check=True).stdout.split()
                if out != [str(want), str(want)]:
                    raise SystemExit("%s=%r: read %s, want %d at both reads (fresh process, read once)" % (name, value, out, want))
    print("PASS: %s read once: %s" % (name, ", ".join("unset" if v is None else v for v, _ in cases)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=None)
    args = parser.parse_args()
    cxx = [args.cxx] if args.cxx else compiler_command("CXX", "clang++", "g++", "c++")
    where = "gpu/vk/vk_memory.cpp"
    mem = (ROOT / where).read_text(encoding="utf-8")
    check_switch_read(cxx, where, "bool collect_ahead_on() {", "collect_ahead_on()", "RX_VK_COLLECT_AHEAD", KILL_ON)
    # (the code under test, as the source has it, in its order)
    pieces = [block(mem, "bool collect_once_on() {", where),
              "namespace {",
              block(mem, "void ranges_less(", where), block(mem, "void ranges_union(", where),
              "bool collect_ahead_on();",
              block(mem, "struct HostRanges {", where) + ";", block(mem, "struct SkipList {", where) + ";",
              block(mem, "const SkipList& collect_skip_ranges(", where), block(mem, "int64_t collect_lost_ranges(", where),
              block(mem, "struct CollectScan {", where) + ";",
              "constexpr uint32_t kPutBack = 1u << 31;",
              block(mem, "struct RangeWalk {", where) + ";",
              block(mem, "void collect_rescan(", where), block(mem, "void collect_put_back(", where),
              block(mem, "CollectScan collect_scan(bool ahead) {", where),
              block(mem, "bool collect_ahead_on() {", where),
              "void collect_ahead_main();",
              block(mem, "struct CollectAhead {", where) + ";",
              "CollectAhead ahead;",
              "thread_local bool ahead_armed = false;",
              block(mem, "void collect_ahead_main() {", where), block(mem, "void collect_ahead_start() {", where),
              block(mem, "bool collect_ahead_take(", where)]
    for decl in ("CollectAhead ahead;", "thread_local bool ahead_armed = false;"):
        if decl not in mem:
            raise SystemExit("vk_memory.cpp: no " + decl)
    make = block(mem, "std::unique_ptr<Capture> capture_make() {", where)
    start = make.index("if (ahead_armed) collect_ahead_start(), ahead_armed = false;")
    if start < make.index("const auto t_scan = std::chrono::steady_clock::now();"):
        raise SystemExit("vk_memory.cpp capture_make: the collection's scan starts before the capture's own is done")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    submit = block(replay, "void submit_q(const uint64_t* handles, int n, uint64_t queue) {", "gpu/vk/vk_replay.cpp")
    if replay.count("memory_capture_submit_collecting()") != 1 or "memory_capture_submit_collecting();" not in \
            submit[:submit.index("std::lock_guard lk(submit_order_mu);")]:
        raise SystemExit("vk_replay.cpp: not the submitting thread's submit with the replay on it alone that arms the scan ahead")
    fixture = (FIXTURE.replace("@CUT@", "\n".join(pieces))
               .replace("@COUNTS@", block(mem, "struct CollectCounts {", where))
               .replace("@ARM@", block(mem, "void memory_capture_submit_collecting() {", where))
               .replace("@COLLECT@", block(mem, "void memory_collect_written() {", where)))
    with tempfile.TemporaryDirectory(prefix="collect-ahead-") as tmp:
        src = Path(tmp) / "ahead.cpp"
        src.write_text(fixture, encoding="utf-8")
        exe = Path(tmp) / "ahead.exe"
        subprocess.run(cxx + ["-std=c++20", "-O1", "-Wall", "-pthread", "-I", str(ROOT), str(src), "-o", str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if k.upper() not in ("RX_VK_COLLECT_ONCE", "RX_VK_COLLECT_AHEAD")}
        env.update(RX_VK_COLLECT_ONCE="1", RX_VK_COLLECT_AHEAD="1")
        subprocess.run([str(exe)], check=True, timeout=300, env=env)


if __name__ == "__main__":
    main()
