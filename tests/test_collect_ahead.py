"""The collection's scan started ahead (gpu/vk/vk_memory.cpp, RX_VK_COLLECT_AHEAD=1) hands its pages to the collection.

The scan's thread and its handover (collect_ahead_main, collect_ahead_start, collect_ahead_take) are cut out of the source
and run with a scan of a mark array of their own (collect_scan's place): a scan asked for runs once and the next take gets
its pages; a take with none asked for says so (the collection scans itself); a second ask while one is under way or not
taken yet is not a second scan; a take waits for a scan under way. With writer threads marking pages while submits come
(start, then take, as the submitting thread does), every page written before a start is in that start's scan or an earlier
one, and none is found twice or lost (each mark taken once). The source checks: the capture starts it only after its own
scan and only when armed; the collection takes it before scanning itself; the submitting thread's submit with the replay
on that thread arms it, and only with RX_VK_COLLECT_ONCE on.

python -I -B tests/test_collect_ahead.py --cxx <compiler>
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402
import srccut   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::fflush(stderr); std::_Exit(1); } } while (0)
static void logf(const char*, ...) {}
static bool env_on(const char*) { return true; }
static int GetCurrentThread() { return 0; }
static void SetThreadDescription(int, const wchar_t*) {}
constexpr int kPages = 4096;
static std::atomic<uint8_t> marks[kPages];
static std::atomic<int> scans{0}, scanning{0};
static std::atomic<bool> slow{false};
struct CollectScan {   // (vk_memory.cpp's: the pages as the host hands them out)
    uint32_t* pages = nullptr;
    int64_t n = 0;
    bool once = false;
    size_t left_ranges = 0;
    uint64_t left_bytes = 0;
};
std::mutex collect_mu;
static CollectScan collect_scan() {   // (the host's walk: every mark taken with an exchange, in order)
    scans++, scanning++;
    if (slow) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CollectScan s;
    s.pages = (uint32_t*)std::malloc(sizeof(uint32_t) * kPages);
    for (uint32_t p = 0; p < kPages; p++)
        if (marks[p].load(std::memory_order_relaxed) && marks[p].exchange(0, std::memory_order_acquire)) s.pages[s.n++] = p;
    s.once = true;
    scanning--;
    return s;
}
@AHEAD@
static CollectScan collect_now() {   // (memory_collect_written's choice)
    CollectScan s;
    if (!collect_ahead_take(s)) {
        std::lock_guard c(collect_mu);
        s = collect_scan();
    }
    return s;
}
int main() {
    CHECK(collect_ahead_on());
    {   // (none asked for: the collection scans itself)
        CollectScan s;
        CHECK(!collect_ahead_take(s));
    }
    {   // (asked for: the next take gets that scan's pages; a second ask while it is under way is not a second scan)
        marks[7] = 1, marks[900] = 1;
        slow = true;
        const int before = scans.load();
        collect_ahead_start();
        collect_ahead_start();
        CollectScan s;
        CHECK(collect_ahead_take(s));   // (waits for it)
        CHECK(scans.load() == before + 1 && s.n == 2 && s.pages[0] == 7 && s.pages[1] == 900);
        std::free(s.pages);
        CHECK(!collect_ahead_take(s));
        // (done and not taken yet: an ask is not a second scan, and the take gets the first)
        marks[11] = 1;
        collect_ahead_start();
        while (scanning.load() || scans.load() == before + 1) std::this_thread::yield();
        marks[12] = 1;
        collect_ahead_start();
        CHECK(collect_ahead_take(s) && s.n == 1 && s.pages[0] == 11 && scans.load() == before + 2);
        std::free(s.pages);
        s = collect_now();   // (the next collection scans itself: page 12, marked after the first ask's scan)
        CHECK(s.n == 1 && s.pages[0] == 12);
        std::free(s.pages);
        slow = false;
    }
    {   // (writers marking while submits come: each page written before a start is found by that scan or an earlier one,
        // and every write is found exactly once)
        std::atomic<bool> stop{false};
        static std::atomic<int64_t> written[kPages];
        std::vector<int64_t> found(kPages, 0);
        std::vector<std::thread> writers;
        for (int w = 0; w < 3; w++)
            writers.emplace_back([&, w] {
                uint64_t x = 0x9E3779B97F4A7C15ull * (w + 1);
                while (!stop.load(std::memory_order_relaxed)) {
                    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                    const uint32_t p = (uint32_t)(x % kPages);
                    // (a write and its mark, release: the lifted code's order; counted when the mark goes from clear to set)
                    if (!marks[p].exchange(1, std::memory_order_acq_rel)) written[p]++;
                }
            });
        for (int submit = 0; submit < 3000; submit++) {
            // (the submitting thread's own writes before its submit: in this submit's scan, ahead or not)
            const uint32_t mine = (uint32_t)((submit * 37) % kPages);
            if (!marks[mine].exchange(1, std::memory_order_acq_rel)) written[mine]++;
            const bool ahead = submit % 3 != 0;   // (some submits with the scan ahead, some without)
            if (ahead) collect_ahead_start();
            CollectScan s = collect_now();
            bool has_mine = false;
            for (int64_t i = 0; i < s.n; i++) found[s.pages[i]]++, has_mine |= s.pages[i] == mine;
            CHECK(has_mine);   // (its own write, before the start: always in the scan it takes)
            std::free(s.pages);
        }
        stop = true;
        for (auto& t : writers) t.join();
        CollectScan s = collect_now();   // (the last marks)
        for (int64_t i = 0; i < s.n; i++) found[s.pages[i]]++;
        std::free(s.pages);
        for (int p = 0; p < kPages; p++) CHECK(found[p] == written[p].load());
    }
    std::printf("PASS: the scan ahead hands its pages to the next collection, once; every write found once, a submit's own "
                "always in its scan (%d scans)\n", scans.load());
    std::fflush(stdout);
    std::_Exit(0);   // (the scan's thread is detached and waits for good, as in the game)
}
"""


def default_cxx():
    """The C++ compiler with no --cxx: CXX, then the configured llvm-mingw (LONGSHOT_MINGW), then clang++, g++ or c++"""
    if os.environ.get("CXX"):
        return os.environ["CXX"]
    mingw = os.environ.get("LONGSHOT_MINGW")
    for name in ("clang++.exe", "clang++"):
        if mingw and os.path.isfile(os.path.join(mingw, "bin", name)):
            return os.path.join(mingw, "bin", name)
    return next(filter(None, map(shutil.which, ("clang++", "g++", "c++"))), "c++")


SWITCH_MAIN = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/vk/compat/longshot_env.h"
static void logf(const char*, ...) {}
@STUBS@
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
ATTEMPT_OFF = ((None, 0), ("0", 0), ("1", 1), ("2", 1), ("off", 0))   # (unset: off)


def check_switch_read(cxx, source, marker, call, name, cases, stubs=""):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    root = Path(__file__).resolve().parents[1]
    fn = srccut.block((root / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@STUBS@", stubs).replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-I", str(root), str(cpp), "-o", str(exe)], check=True)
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
    args.cxx = args.cxx or default_cxx()
    check_switch_read(args.cxx, "gpu/vk/vk_memory.cpp", "bool collect_ahead_on() {", "collect_ahead_on()", "RX_VK_COLLECT_AHEAD", ATTEMPT_OFF)
    where = "gpu/vk/vk_memory.cpp"
    mem = (ROOT / where).read_text(encoding="utf-8")
    ahead = between(mem, "bool collect_ahead_on() {", "/// (longshot, every 600 collections) what the scan outside", where)
    for needle in ('env_on("RX_VK_COLLECT_AHEAD")', "std::lock_guard c(collect_mu);", "s = collect_scan();",
                   "if (ahead.busy || ahead.ready) return;", "ahead.cv.wait(lk, [] { return ahead.ready; });"):
        if needle not in ahead:
            raise SystemExit("vk_memory.cpp: the scan ahead no longer has: " + needle)
    make = block(mem, "std::unique_ptr<Capture> capture_make() {", where)
    start = make.index("if (ahead_armed) collect_ahead_start(), ahead_armed = false;")
    if start < make.index("const auto t_scan = std::chrono::steady_clock::now();"):
        raise SystemExit("vk_memory.cpp capture_make: the collection's scan starts before the capture's own is done")
    collect = block(mem, "void memory_collect_written() {", where)
    if collect.index("collect_ahead_take(s)") > collect.index("s = collect_scan();"):
        raise SystemExit("vk_memory.cpp memory_collect_written: it scans before it takes the scan started ahead")
    arm = block(mem, "void memory_capture_submit_collecting() {", where)
    if "ahead_armed = collect_ahead_on() && collect_once_on();" not in arm or "ahead_armed = false;" not in arm:
        raise SystemExit("vk_memory.cpp memory_capture_submit_collecting: armed otherwise than with RX_VK_COLLECT_ONCE, or left armed")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    submit = block(replay, "void submit_q(const uint64_t* handles, int n, uint64_t queue) {", "gpu/vk/vk_replay.cpp")
    if replay.count("memory_capture_submit_collecting()") != 1 or "memory_capture_submit_collecting();" not in \
            submit[:submit.index("std::lock_guard lk(submit_order_mu);")]:
        raise SystemExit("vk_replay.cpp: not the submitting thread's submit with the replay on it alone that arms the scan ahead")
    with tempfile.TemporaryDirectory(prefix="collect-ahead-") as tmp:
        src = Path(tmp) / "ahead.cpp"
        src.write_text(FIXTURE.replace("@AHEAD@", ahead), encoding="utf-8")
        exe = Path(tmp) / "ahead.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-pthread", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
