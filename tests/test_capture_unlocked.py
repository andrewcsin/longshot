"""A large capture copied after the submits' order lock (gpu/vk/vk_memory.cpp, RX_VK_CAPTURE_UNLOCKED_MB, 16 MB by default).

A submit's capture was copied under submit_order_mu, the lock that keeps the captures in the order of their jobs: a load's
capture (100-250 MB, 30-58 ms) held the game's other thread at its next submit or CPU event signal for the whole copy. Now
a capture of RX_VK_CAPTURE_UNLOCKED_MB or more is queued, as pending, under the lock and copied by its own thread after it
(CaptureLater::finish); the replay's take of it waits for the copy.

memory_capture_submit, capture_unlocked_bytes, CaptureLater::finish, memory_take_capture and the Capture struct are taken
from the source as they are and run with a stand-in capture_copy that takes 400 ms for a large capture:
  - unset (16 MB): a second thread's submit made while the large capture copies goes through at once, not 400 ms later;
    the replay takes the two captures in their order, the large one only once it is copied (its take waited for it); a
    small capture is copied before it is queued, under the lock;
  - RX_VK_CAPTURE_UNLOCKED_MB=0: the second submit waits for the copy, as before, and no take waits;
  - a copy that throws still lets the take have the capture (it never waits for ever);
  - memory_capture_submit without a CaptureLater (RX_VK_ASYNC=0's path, whose take follows on the same thread) copies at once.
The callers are read as text: submit_q and event_signal_queued queue the capture and the job under submit_order_mu and
finish the copy after its scope; the RX_VK_ASYNC=0 path passes no CaptureLater; memory_capture_now copies what it makes.

python -I -B tests/test_capture_unlocked.py [--cxx g++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#define CHECK(ok) do { if (!(ok)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); std::fflush(stderr); std::_Exit(1); } } while (0)
void logf(const char*, ...) {}
using VkBuffer = uintptr_t;
#define VK_NULL_HANDLE 0
struct VmaAllocationT {};
using VmaAllocation = VmaAllocationT*;
@LATER@;
namespace {
@CAPTURE@;
std::mutex cap_mu;
std::condition_variable cap_copied;
std::deque<std::unique_ptr<Capture>> captures;
std::atomic<uint64_t> captures_begun{0};
std::atomic<int64_t> st_unl_take_waits{0}, st_unl_take_wait_ns{0};
bool mem_check_on() { return false; }
[[maybe_unused]] thread_local uint64_t mem_check_made_seq = 0;   // (set by the cut code, read by nothing here: newer clang's -Wunused-but-set-global)
struct Checker { uint64_t capture_made() { return 0; } } checker;
Checker& mem_checker() { return checker; }
uint64_t mem_completed = 0;
bool capture_on() { return true; }
void capture_late_at_replay(Capture&) {}
void mem_check_take(const Capture*, uint64_t) {}

// (stand-ins: capture_make takes the number of pages asked for; capture_copy takes 400 ms over a large one, and notes it copied)
thread_local int64_t pages_asked = 0;
std::atomic<bool> copy_throws{false};
std::unique_ptr<Capture> capture_make() {
    auto c = std::make_unique<Capture>();
    c->begun_at = captures_begun.fetch_add(1) + 1;
    c->pages.assign((size_t)pages_asked, 7u);
    return c;
}
void capture_copy(Capture& c) {
    if (c.pages.size() >= 4096) std::this_thread::sleep_for(std::chrono::milliseconds(400));
    if (copy_throws.load()) throw std::runtime_error("copy");
    c.nbytes = c.pages.size() * 4096;
}
std::mutex taken_mu;
std::vector<uint64_t> taken;   // (each take's capture, by the order it was begun in)
bool take_capture(std::unique_ptr<Capture> c, uint64_t, uint64_t) {
    CHECK(!c->pending);
    if (!copy_throws.load()) CHECK(c->nbytes == c->pages.size() * 4096);   // (never before its copy)
    std::lock_guard lk(taken_mu);
    taken.push_back(c->begun_at);
    return true;
}
}  // namespace
@UNLOCKED@
@SUBMIT@
@FINISH@
@TAKE@

// (submit_q's shape with the render thread: the capture and the job queued under the order lock, the copy after it)
std::mutex submit_order_mu;
std::mutex jobs_mu;
std::condition_variable jobs_cv;
std::deque<int> jobs;
double submit_ms(int64_t pages) {
    const auto t0 = std::chrono::steady_clock::now();
    pages_asked = pages;
    CaptureLater later;
    {
        std::lock_guard lk(submit_order_mu);
        memory_capture_submit(&later);
        {
            std::lock_guard j(jobs_mu);
            jobs.push_back(1);
        }
        jobs_cv.notify_one();
    }
    later.finish();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
void replay(int n) {   // (the render thread: a take for each job, in order)
    for (int i = 0; i < n; i++) {
        {
            std::unique_lock lk(jobs_mu);
            jobs_cv.wait(lk, [] { return !jobs.empty(); });
            jobs.pop_front();
        }
        CHECK(memory_take_capture(0, 0));
    }
}
bool queued_pending() {
    std::lock_guard lk(cap_mu);
    return !captures.empty() && captures.back()->pending;
}
int main(int argc, char** argv) {
    std::thread([] { std::this_thread::sleep_for(std::chrono::seconds(20)); std::fputs("hung\n", stderr); std::_Exit(3); }).detach();
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "default" || mode == "off") {
        const bool unlocked = mode == "default";
        CHECK(capture_unlocked_bytes() == (unlocked ? (16ull << 20) : 0));
        std::thread r(replay, 2);
        std::thread big([] { submit_ms(65536); });   // (256 MB: a load's)
        while (captures_begun.load() < 1) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));   // (inside its copy)
        if (unlocked) CHECK(captures.empty() || queued_pending() || taken.size() == 0);
        const double small = submit_ms(100);   // (the other thread's submit, 0.4 MB: copied under the lock)
        big.join();
        r.join();
        std::printf("%s: the second submit took %.0f ms, %lld takes waited\n", mode.c_str(), small, (long long)st_unl_take_waits.load());
        if (unlocked) {
            CHECK(small < 200);                         // (not behind the large copy)
            CHECK(st_unl_take_waits.load() == 1);       // (the take of the large one waited for its copy)
        } else {
            CHECK(small >= 300);                        // (behind the copy, as before)
            CHECK(st_unl_take_waits.load() == 0);
        }
        CHECK((taken == std::vector<uint64_t>{1, 2}));  // (in the order they were queued)
    } else if (mode == "throws") {
        copy_throws = true;
        std::thread r(replay, 1);
        try {
            submit_ms(65536);
        } catch (const std::runtime_error&) {
        }
        r.join();   // (the take had it: its wait ended)
        CHECK(taken.size() == 1);
    } else if (mode == "sync") {
        pages_asked = 65536;
        memory_capture_submit(nullptr);   // (no CaptureLater, as RX_VK_ASYNC=0 calls it: copied at once)
        std::lock_guard lk(cap_mu);
        CHECK(captures.size() == 1 && !captures.back()->pending && captures.back()->nbytes == 65536ull * 4096);
    } else {
        return 2;
    }
    std::puts("ok");
    std::fflush(stdout);
    std::_Exit(0);
}
'''


def need(what, text, needles):
    for n in needles:
        if n not in text:
            raise SystemExit("FAIL: %s no longer has: %s" % (what, n))


def in_order(what, text, needles):
    at = [text.find(n) for n in needles]
    if -1 in at or at != sorted(at):
        raise SystemExit("FAIL: %s: not in this order: %s" % (what, " < ".join(needles)))


def check_callers(replay, memory, switches):
    submit = block(replay, "void submit_q(const uint64_t* handles, int n, uint64_t queue) {")
    need("submit_q", submit, ["std::lock_guard order(sync_order_mu);", "CaptureLater later;"])
    sync, threaded = submit.split("std::lock_guard order(sync_order_mu);", 1)[1].split("CaptureLater later;", 1)
    need("submit_q's RX_VK_ASYNC=0 path", sync, ["memory_capture_submit();"])   # (its take follows on this thread: no copy left)
    if "CaptureLater" in sync:
        raise SystemExit("FAIL: submit_q: the RX_VK_ASYNC=0 path must copy its capture at once")
    for name, fn in (("submit_q", "CaptureLater later;" + threaded),
                     ("event_signal_queued", block(replay, "void event_signal_queued(uint64_t gpu, uint32_t value) {"))):
        in_order(name, fn, ["CaptureLater later;", "std::lock_guard lk(submit_order_mu);", "memory_capture_submit(&later);",
                            "enqueue(std::move(j));", "later.finish();"])
        locked = fn[fn.index("std::lock_guard lk(submit_order_mu);"):fn.index("later.finish();")]
        if not locked.rstrip().endswith("}"):
            raise SystemExit("FAIL: %s: the copy (later.finish) must come after the order lock's scope is closed" % name)
    now = block(memory, "bool memory_capture_now(uint64_t value, uint64_t completed) {")
    in_order("memory_capture_now", now, ["capture_make();", "if (c) capture_copy(*c);", "take_capture("])
    sub = block(memory, "void memory_capture_submit(CaptureLater* later) {")
    in_order("memory_capture_submit", sub, ["capture_make();", "if (!after) capture_copy(*c);", "c->pending = after;",
                                             "captures.push_back(std::move(c));"])
    need("memory_take_capture", block(memory, "bool memory_take_capture(uint64_t value, uint64_t completed) {"),
         ["cap_copied.wait(lk, [&] { return !c->pending; });"])
    need("switches.def", switches, ["SW(RX_VK_CAPTURE_UNLOCKED_MB, kill, int,"])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = ap.parse_args()
    memory = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    header = (ROOT / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    switches = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    check_callers(replay, memory, switches)
    code = (FIXTURE.replace("@LATER@", block(header, "struct CaptureLater {"))
            .replace("@CAPTURE@", block(memory, "struct Capture {"))
            .replace("@UNLOCKED@", block(memory, "uint64_t capture_unlocked_bytes() {"))
            .replace("@SUBMIT@", block(memory, "void memory_capture_submit(CaptureLater* later) {"))
            .replace("@FINISH@", block(memory, "void CaptureLater::finish() {"))
            .replace("@TAKE@", block(memory, "bool memory_take_capture(uint64_t value, uint64_t completed) {")))
    with tempfile.TemporaryDirectory(prefix="capture-unlocked-") as d:
        c = os.path.join(d, "t.cpp")
        exe = os.path.join(d, "t.exe")
        Path(c).write_text(code, encoding="utf-8")
        r = subprocess.run([a.cxx, "-std=c++20", "-O1", "-pthread", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", c, "-o", exe],
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("compile failed")
        for mode, value in (("default", None), ("off", "0"), ("throws", None), ("sync", None)):
            env = dict(os.environ)
            env.pop("RX_VK_CAPTURE_UNLOCKED_MB", None)
            if value is not None:
                env["RX_VK_CAPTURE_UNLOCKED_MB"] = value
            r = subprocess.run([exe, mode], capture_output=True, text=True, env=env, timeout=60)
            out = (r.stdout + r.stderr).strip()
            print("  %s: %s" % (mode, out.replace("\n", " | ")))
            if r.returncode:
                raise SystemExit("FAIL: %s" % mode)
    print("PASS: a large capture is copied after the order lock; another thread's submit does not wait for it, the replay's take "
          "does, in order; =0 is as before; a failed copy is not waited for; RX_VK_ASYNC=0 copies at once")


if __name__ == "__main__":
    main()
