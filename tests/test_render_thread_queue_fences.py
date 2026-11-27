"""Execute fence_q and wait_own_recording as the render thread runs them: a fence of one queue is that queue's work.

NVN's fences are per queue. Without the render thread the replay keeps that since 8c28ed70: a fence is its queue's last
submission, and a wait for it waits for the recording that submission was finished in. With the render thread (RX_VK_ASYNC,
Threaded rendering's On and Auto) a fence was the newest submission of any queue, and a wait for it waited for the shared
timeline, which signals a value only once no older submission of any queue is stopped at an event wait: OoT's main thread
waited each frame for its scene queue's fence and with it for the presentation queues' work stopped until the CPU's signal.
The statements are cut from gpu/vk/vk_replay.cpp and run against stand-ins for the queues and the timelines. No GPU or game.

python -I -B tests/test_render_thread_queue_fences.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
using VkSemaphore = void*;
#include <atomic>
static bool async = true, sync_waits = false, pq_off = false;
static bool async_on() { return async; }
static bool sync_waits_on() { return sync_waits; }
static bool per_queue_fences_off() { return pq_off; }
static uint64_t q_values = 0;                 // (the newest value of any queue)
static uint64_t fence() { return q_values; }
static std::mutex sync_order_mu;
static std::unordered_map<uint64_t, uint64_t> q_last;   // (the submitting thread's replay)
[[maybe_unused]] static std::mutex q_own_mu;
[[maybe_unused]] static std::unordered_map<uint64_t, uint64_t> q_own;    // (the render thread's)
[[maybe_unused]] static uint64_t q_own_present = 0;
[[maybe_unused]] static VkSemaphore rec_timeline = (VkSemaphore)1;
static std::mutex rec_map_mu;
static std::map<uint64_t, uint64_t> value_rec;
static std::condition_variable rec_map_cv;
static std::atomic<uint64_t> shared_done{0};  // (the shared timeline, held back by a stopped queue)
static std::atomic<uint64_t> rec_reached{0};  // (the recordings' timeline)
[[maybe_unused]] static uint64_t completed() { return shared_done.load(); }
[[maybe_unused]] static void wait_rec_seq(uint64_t seq, uint64_t, int* ok) { *ok = rec_reached.load() >= seq; }
enum JobKind { JOB_SUBMIT, JOB_PRESENT };
struct Job { JobKind kind; uint64_t queue = 0, value = 0; };
static void numbered(Job& j) {   // (enqueue: the value, then what it notes)
    j.value = ++q_values;
    /* ENQUEUE */
    /* ENQUEUE_PRESENT */
}
/* FENCE_Q */
/* WAIT_OWN */
static int failures;
static void expect(bool good, const char* what) {
    std::printf("%s  %s\n", good ? "ok  " : "FAIL", what);
    failures += !good;
}
int main() {
    const uint64_t scene = 0x1010, present = 0x1020;
    Job a{JOB_SUBMIT, scene}, b{JOB_SUBMIT, present}, c{JOB_SUBMIT, scene}, d{JOB_SUBMIT, present};
    numbered(a);   // 1: the scene queue
    numbered(b);   // 2: a presentation queue, stopped at an event wait (the CPU's signal comes later)
    numbered(c);   // 3: the scene queue
    numbered(d);   // 4: the presentation queue, behind its stopped work
    expect(fence_q(scene) == 3, "the render thread: a fence of the scene queue is its own last submission (3), not the newest (4)");
    expect(fence_q(present) == 4, "a fence of the presentation queue is its own last submission");
    // the scene's submissions recorded whole (recordings 1 and 2); the shared timeline stays at 1, held back by submission 2
    value_rec[1] = 1, value_rec[3] = 2, rec_reached = 2, shared_done = 1;
    int ok = 0;
    uint64_t t = 50'000'000;
    expect(wait_own_recording(3, t, &ok) && ok == 1,
           "a wait for the scene's fence ends with its recording, while another queue's stopped work holds the timeline");
    // not recorded yet: the render thread maps it a moment later and wakes the waiter
    std::thread late([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        {
            std::lock_guard mk(rec_map_mu);
            value_rec[5] = 3;
        }
        rec_reached = 3;
        rec_map_cv.notify_all();
    });
    Job e{JOB_SUBMIT, scene};
    numbered(e);   // 5
    ok = 0, t = 2'000'000'000ull;
    const auto t0 = std::chrono::steady_clock::now();
    const bool w = wait_own_recording(5, t, &ok);
    late.join();
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    expect(w && ok == 1 && ms < 500, "a fence recorded while it is waited for: woken by the mapping, not by the wait's time");
    // never recorded within the wait's time (its queue stopped): false, the time used up; the caller goes on as before
    Job g{JOB_SUBMIT, present};
    numbered(g);   // 6
    ok = 0, t = 3'000'000;
    expect(!wait_own_recording(6, t, &ok) && t == 0, "not recorded within the wait's time: left to the shared timeline");
    // a value the map no longer holds that the timeline has passed: done
    shared_done = 7;
    ok = 0, t = 3'000'000;
    expect(wait_own_recording(7, t, &ok) && ok == 1, "a value the timeline has passed: done without its recording");
    // a fence taken after a present covers the present (it carries no queue), as on main; a submit after it is newer again
    Job pr{JOB_PRESENT};
    numbered(pr);   // 8
    expect(fence_q(scene) == pr.value, "a fence taken after a present is the present's value (as main)");
    Job h{JOB_SUBMIT, scene};
    numbered(h);   // 9
    expect(fence_q(scene) == h.value, "a submit after the present: the queue's own value again");
    // RX_VK_PER_QUEUE_FENCES=0: the newest value, as before
    pq_off = true;
    expect(fence_q(scene) == fence(), "RX_VK_PER_QUEUE_FENCES=0: a fence is the newest submission of any queue");
    pq_off = false;
    // without the render thread: the submitting thread's table, as before
    async = false, sync_waits = true;
    q_last[scene] = 1;
    expect(fence_q(scene) == 1, "without the render thread: the submitting thread's table (q_last)");
    if (failures) return 1;
    std::printf("PASS: with the render thread a fence is its own queue's work, as without it\n");
    return 0;
}
"""


# (main before this change: enqueue notes no queue's own value, and the render thread's wait has no step of its own: it
# goes on to the shared timeline at once, which this stand-in says as "not done here")
MAIN_WAIT = """
static bool wait_own_recording(uint64_t, uint64_t&, int*) { return false; }   // (none: the shared timeline)
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = p.parse_args()
    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    from srccut import block
    source = (a.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    fixture = FIXTURE.replace("/* FENCE_Q */", block(source, "uint64_t fence_q(uint64_t queue) {"))
    own = "bool wait_own_recording(uint64_t f, uint64_t& timeout_ns, int* ok) {"
    fixture = fixture.replace("/* WAIT_OWN */", block(source, own) if own in source else MAIN_WAIT)
    enqueue = block(source, "void enqueue(Job&& j) {")
    note = "if (j.kind == JOB_SUBMIT && j.queue) {   // (fence_q's value for this queue)"
    fixture = fixture.replace("/* ENQUEUE */", block(enqueue, note) if note in enqueue else "")
    present = "if (j.kind == JOB_PRESENT) {   // (fence_q: a fence taken after the present covers it)"
    fixture = fixture.replace("/* ENQUEUE_PRESENT */", block(enqueue, present) if present in enqueue else "")
    with tempfile.TemporaryDirectory(prefix="queue-fences-") as temp:
        src = Path(temp) / "queue_fences.cpp"
        exe = Path(temp) / "queue_fences.exe"   # (the name llvm-mingw writes on Windows; any name runs on Linux)
        src.write_text(fixture, encoding="utf-8")
        flags = ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror"] + ([] if os.name == "nt" else ["-pthread"])
        subprocess.run([a.cxx, *flags, str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30)
        print(r.stdout, end="")
        raise SystemExit(r.returncode)


if __name__ == "__main__":
    main()
