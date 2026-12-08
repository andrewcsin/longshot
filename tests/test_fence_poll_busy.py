"""A fence poll answers at once, and rightly, while the replay's locks are held (gpu/vk/vk_replay.cpp's wait_inner).

With the render thread off, nvnSyncWait polls (no timeout) before it gives the game's core up. A poll took sync_order_mu, which
a submission's whole replay and a present hold, and, with a batch held, dev.present_mu, which a present holds: the game's
thread waited there with its core held. A poll now only tries both. But a busy order lock says nothing of the fence: it can
be another queue's replay or a present. With an older queue stopped (the timeline below the fence) and the fence's own queue
recorded whole, a poll that answered "not done" when the lock was busy told the game TIMEOUT_EXPIRED for a fence its own
queue had passed. A queue's submission replayed whole is published with its recording (value_whole) for the poll to read
without the lock; a recording tagged with a stopped submission's value (value_rec) is not that, and must not answer it.

The actual wait_inner, wait_recorded, wait_recorded_whole, wait_rec_seq, queue_flush_for and time_left, compiled against
stand-ins, each poll run while another thread holds a lock: it must come back within 2 s with the right answer. And the
source: value_whole is filled only from the submissions run_submit replayed whole, a queue's. With the render thread on, a
poll's flush is as it was (the lock waited for, the parts let settle).

Not modelled: recorder parts still unsettled (settle_parts always says settled), the render thread's own paths, and the
publishing side (run_submit -> map_recording), which is checked only by its source text.

    python -I -B tests/test_fence_poll_busy.py [--cxx g++] [--source gpu/vk/vk_replay.cpp]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


FIXTURE = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#define logf fixture_logf
typedef int VkResult;
typedef void* VkSemaphore;
typedef void* VkDevice;
enum { VK_SUCCESS = 0, VK_TIMEOUT = 2, VK_ERROR_DEVICE_LOST = -4, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO = 1 };
struct VkSemaphoreWaitInfo { int sType; const void* pNext; unsigned flags; unsigned semaphoreCount;
                             const VkSemaphore* pSemaphores; const uint64_t* pValues; };
static struct { VkDevice device; std::mutex present_mu; } dev;
static VkSemaphore timeline = (VkSemaphore)1, rec_timeline = (VkSemaphore)2;
static std::atomic<uint64_t> gpu_done{0}, rec_done{0};   // (what the GPU reached on the submissions' and the recordings' timelines)
static uint64_t completed() { return gpu_done.load(); }
static VkResult vkGetSemaphoreCounterValue(VkDevice, VkSemaphore s, uint64_t* v) {
    *v = s == rec_timeline ? rec_done.load() : gpu_done.load();
    return VK_SUCCESS;
}
static VkResult vkWaitSemaphores(VkDevice, const VkSemaphoreWaitInfo* wi, uint64_t) {   // (nothing advances while it waits)
    const uint64_t at = wi->pSemaphores[0] == rec_timeline ? rec_done.load() : gpu_done.load();
    return at >= *wi->pValues ? VK_SUCCESS : VK_TIMEOUT;
}
thread_local int64_t gf_waited_ns = 0;
static int64_t gf_now() { return 1; }
static bool fps_breakdown_on() { return false; }
struct FpsFenceWait { explicit FpsFenceWait(bool) {} ~FpsFenceWait() {} };
struct FpsRender { FpsRender() {} ~FpsRender() {} };
struct FpsWait { explicit FpsWait(int) {} ~FpsWait() {} };
static int fps_gpu_wait_kind() { return 0; }
static void gate_need_value(uint64_t) {}
enum { FR_WAIT = 3 };
static bool render_thread = false;
static bool async_on() { return render_thread; }
static bool sync_waits_on() { return true; }
static bool per_queue_fences_off() { return false; }
static struct { int wait_hold_us = 0; } settings;   // (the menu's wait hold, Auto)
static const auto& settings_start() { return settings; }
std::mutex sync_order_mu, rec_map_mu;
std::map<uint64_t, uint64_t> value_rec, value_whole, value_queue;
struct QueueRun {
    bool waiting = false;
    uint64_t value = 0;
    std::vector<uint64_t> later;
    bool blocked() const { return waiting || !later.empty(); }
    uint64_t oldest() const { return waiting ? value : later.front(); }
};
std::unordered_map<uint64_t, QueueRun> qruns;
std::atomic<int> blocked_n{0};
static uint64_t oldest_unfinished() {
    uint64_t m = UINT64_MAX;
    for (const auto& [queue, q] : qruns)
        if (q.blocked()) m = std::min(m, q.oldest());
    return m;
}
static void sync_drain(int) {}
struct GpuWaiter { explicit GpuWaiter(bool) {} ~GpuWaiter() {} };
std::atomic<uint64_t> pushed{0};
static void fixture_logf(const char*, ...) {}
static void device_lost() {}
static void wait_lost(const char*, uint64_t) {}
thread_local VkResult wait_rec_result = VK_SUCCESS;
static bool wait_seq_submitted(uint64_t, uint64_t&) { return true; }
namespace rec {
enum Bound { B_QUEUE_LOCK };
struct Settled { Settled() {} ~Settled() {} };
static uint64_t settle_asked = 0;   // (how long the last flush let the parts settle)
static bool settle_parts(Bound, uint64_t ns) { settle_asked = ns; return true; }   // (no recorder parts outstanding: settled at once)
}
std::atomic<bool> pend_held{false};
static struct { std::vector<int> cbs; } pend;
[[maybe_unused]] static int flush_reason = 0;   // (set by the code under test, read by nothing here: clang's unused-but-set-global)
static std::atomic<int> flushes{0};
static void queue_flush_locked() { flushes++, pend.cbs.clear(), pend_held = false; }

FUNCTIONS

static int failures = 0;
static void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}
struct Holder {   // (another thread holds the mutex: a present, another queue's replay)
    std::thread t;
    std::atomic<bool> held{false}, go_on{false};
    void take(std::mutex& m) {
        t = std::thread([&] {
            std::lock_guard lk(m);
            held = true;
            while (!go_on) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        while (!held) std::this_thread::yield();
    }
    void release() { go_on = true, t.join(); }
};
/// f run on a thread of its own while the mutexes are held elsewhere: whether it came back within 2 s (*r: what it gave)
template <class F> static bool prompt(std::vector<std::mutex*> busy, F f, int* r) {
    std::vector<Holder> hs(busy.size());
    for (size_t i = 0; i < busy.size(); i++) hs[i].take(*busy[i]);
    std::atomic<bool> done{false};
    std::thread t([&] { *r = f(), done = true; });
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!done && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool in_time = done;
    for (auto& h : hs) h.release();   // (one that waited behind them comes back now)
    t.join();
    return in_time;
}
int main() {
    const uint64_t A = 0xa, B = 0xb;
    // (queue A stopped at its submission 4's wait: the submissions' timeline stays at 2. Queue B's 7 is recorded whole, its
    // recording 3 done on the GPU. A recording tagged 4 (a stopped submission's part) is done too: not 4 itself)
    gpu_done = 2, rec_done = 3;
    qruns[A].waiting = true, qruns[A].value = 4, blocked_n = 1;
    value_queue = {{4, A}, {7, B}, {8, B}};
    value_rec = {{4, 3}, {7, 3}, {8, 5}};
    value_whole = {{7, 3}, {8, 5}};   // (8: recorded whole, its recording not done yet)
    int r = -1;

    bool in_time = prompt({}, [] { return wait_inner(7, 0); }, &r);
    check(in_time && r == 1, "a poll for a queue's fence its queue has passed, the locks free: signalled");
    in_time = prompt({&sync_order_mu}, [] { return wait_inner(7, 0); }, &r);
    check(in_time && r == 1, "the same with the order lock held by other work: signalled, at once");
    in_time = prompt({&sync_order_mu}, [] { return wait_inner(4, 0); }, &r);
    check(in_time && r == 0, "a poll for a stopped submission's fence, the order lock held: not done (its part's recording is not it)");
    in_time = prompt({}, [] { return wait_inner(4, 0); }, &r);
    check(in_time && r == 0, "the same, the lock free: not done");
    in_time = prompt({&sync_order_mu}, [] { return wait_inner(8, 0); }, &r);
    check(in_time && r == 0, "a poll for a fence recorded whole, its recording not done, the order lock held: not done");
    in_time = prompt({&sync_order_mu}, [] { return wait_inner(9, 0); }, &r);
    check(in_time && r == 0, "a poll for a fence nobody published, the order lock held: the timeline answers (not reached)");
    in_time = prompt({&sync_order_mu}, [] { return wait_inner(7, 1000000000ull); }, &r);
    check(!in_time && r == 1, "a wait with a timeout, the order lock held, still waits for it (not a poll's answer), then signals");

    // (a batch held, no recorder part outstanding (settled), a present holding dev.present_mu)
    pend.cbs = {1}, pend_held = true, flushes = 0;
    in_time = prompt({&dev.present_mu}, [] { return (int)queue_flush_for(FR_WAIT, 0); }, &r);
    check(in_time && flushes == 0 && pend_held, "a poll's flush with a batch held and the parts settled does not wait for a present");
    in_time = prompt({&dev.present_mu}, [] { return wait_inner(9, 0); }, &r);
    check(in_time && r == 0 && flushes == 0, "a poll with a batch held and a present under way: not done, at once");
    in_time = prompt({&dev.present_mu}, [] { return wait_inner(8, 0); }, &r);
    check(in_time && r == 0 && flushes == 0, "the same for a fence whose recording waits in the batch (wait_rec_seq's flush)");
    in_time = prompt({&dev.present_mu, &sync_order_mu}, [] { return wait_inner(7, 0); }, &r);
    check(in_time && r == 1, "a poll for a queue's passed fence with both locks held: signalled, at once");
    in_time = prompt({}, [] { return (int)queue_flush_for(FR_WAIT, 0); }, &r);
    check(in_time && flushes == 1 && !pend_held, "a poll's flush with the lock free sends the batch");

    // (a wait's flush, not a poll's, still waits for the lock and sends the batch)
    pend.cbs = {1}, pend_held = true, flushes = 0;
    {
        Holder h;
        h.take(dev.present_mu);
        std::atomic<bool> done{false};
        std::thread t([&] { queue_flush_for(FR_WAIT), done = true; });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const bool early = done;
        h.release();
        t.join();
        check(!early && flushes == 1, "a wait's flush waits for dev.present_mu and then sends the batch");
    }
    // (the render thread on: the game's thread does not poll with its core held there, and a poll's flush stays as it was,
    // the lock waited for and the parts let settle (batch_submits' RADV default, batch_poll_us))
    render_thread = true;
    for (int seq_flush = 0; seq_flush < 2; seq_flush++) {
        pend.cbs = {1}, pend_held = true, flushes = 0, rec::settle_asked = 0;
        Holder h;
        h.take(dev.present_mu);
        std::atomic<bool> done{false};
        std::thread t([&] {
            int ok = 0;
            if (seq_flush) wait_rec_seq(5, 0, &ok);
            else queue_flush_for(FR_WAIT, 0);
            done = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const bool early = done;
        h.release();
        t.join();
        if (seq_flush)
            check(!early && flushes == 1 && rec::settle_asked == UINT64_MAX,
                  "render thread on: a poll's wait_rec_seq flush lets the parts settle, waits for dev.present_mu, sends the batch");
        else
            check(!early && flushes == 1, "render thread on: a poll's flush waits for dev.present_mu and sends the batch");
    }
    render_thread = false;
    std::printf("%s\n", failures ? "FAIL" : "PASS: a fence poll answers at once and rightly while the order lock or a present is held");
    return failures ? 1 : 0;
}
'''


def check_source(source):
    def need(ok, why):
        if not ok:
            raise SystemExit("FAIL: " + why)
    run = block(source, "bool run_submit(")
    whole = "if (queue) rec_open_whole.push_back(value);"
    need(source.count("rec_open_whole.push_back(") == 1 and whole in run,
         "a submission is published as replayed whole somewhere else than run_submit")
    finished = "    } else {\n        done_max = std::max(done_max, value);\n        rec_open_values.push_back(value);\n        " + whole
    need(finished in run, "run_submit publishes a submission as whole outside the branch where it finished (not stopped)")
    submit = block(source, "void submit_recording(")
    start = submit.index("const auto map_recording = [&] {")
    maps = submit[start:submit.index("\n    };\n", start)]
    need(source.count("value_whole.emplace(") == 1 and "for (uint64_t v : rec_open_whole) value_whole.emplace(v, seq);" in maps
         and "rec_open_whole.clear();" in maps,
         "value_whole is filled somewhere else than map_recording, or from something else than rec_open_whole")
    wait = block(source, "int wait_inner(uint64_t f, uint64_t timeout_ns) {")
    need("if (busy && wait_recorded_whole(f, timeout_ns, &ok)) return ok;" in wait, "a poll that finds the order lock busy no longer "
         "reads its fence's published recording")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--source", type=Path, default=ROOT / "gpu/vk/vk_replay.cpp")
    a = p.parse_args()
    source = a.source.read_text(encoding="utf-8")
    functions = [block(source, "uint64_t time_left(uint64_t timeout_ns, uint64_t spent) {"),
                 block(source, "uint64_t queue_flush_for(int why, uint64_t settle_ns = UINT64_MAX) {"),
                 "static void wait_rec_seq(uint64_t seq, uint64_t timeout_ns, int* ok);\n",
                 block(source, "bool wait_recorded(uint64_t f, uint64_t timeout_ns, int* ok) {")]
    if "bool wait_recorded_whole(" in source:   # (check_source below needs it: missing, the poll is judged without it)
        functions.append(block(source, "bool wait_recorded_whole(uint64_t f, uint64_t timeout_ns, int* ok) {"))
    functions += [block(source, "static void wait_rec_seq(uint64_t seq, uint64_t timeout_ns, int* ok) {"),
                  block(source, "int wait_inner(uint64_t f, uint64_t timeout_ns) {")]
    code = FIXTURE.replace("FUNCTIONS", "\n".join(functions))
    with tempfile.TemporaryDirectory(prefix="fence-poll-") as tmp:
        cpp, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
        cpp.write_text(code, encoding="utf-8")
        cmd = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
               "-Wno-missing-field-initializers", str(cpp), "-o", str(exe)]
        if os.name != "nt":
            cmd.append("-pthread")
        subprocess.run(cmd, check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit(r.returncode)
    check_source(source)


if __name__ == "__main__":
    main()
