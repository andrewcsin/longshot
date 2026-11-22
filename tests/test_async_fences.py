"""RX_VK_ASYNC_FENCES (gpu/vk/vk_replay.cpp async_fence_q, async_wait_fence, async_fences_done): with the replay on its own
thread (RX_VK_ASYNC=1), a fence of one queue (nvnQueueFenceSync) is that queue's last submission handed over, or the last
present handed over if that came later, and the wait for a submission is for that queue's work recorded whole, then for its
last recording, not for every queue's work on the main timeline. No game or GPU required.

Cuts the real async_fence_q, async_wait_fence and async_fences_done out of vk_replay.cpp and runs them against stand-in
queue maps, stopped queues and recordings' wait:

  - a queue with no submission handed over yet: every queue's fence (the values handed out);
  - a present handed over after the queue's last submission (a value of its own, no queue): the queue's fence is not
    earlier than the present, as the fence of every queue's work was, and is waited for on the main timeline; a submission
    of the queue after it is the queue's fence again;
  - a queue recorded whole up to the value: its recording waited for, with what is left of the timeout, and its answer
    passed on: done, not done in the time given, or not known (the value not finished yet: the main timeline, as before);
  - not recorded whole: a poll answers not done; a wait ends at its timeout, not done; a wait ends when the replay thread
    records the queue up to the value (async_fences_done);
  - a queue stopped at a wait is recorded whole only up to before its oldest stopped submission.

Then reads the source: fence_q and wait take this path with the switch (wait_inner: before the hold of stopped work and the
main timeline's wait, vkWaitSemaphores), the replay thread notes each job and each look at the stopped queues, enqueue notes
each submit's queue, and the switch is off by default (an attempt: =1 on) and only with RX_VK_ASYNC=1, its row saying so.

python -I -B tests/test_async_fences.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
import srccut   # noqa: E402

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
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
std::atomic<uint64_t> q_values{0};
std::mutex q_mu;
std::condition_variable q_reached;
int q_reach_waiters = 0;
std::unordered_map<uint64_t, uint64_t> aq_last, aq_seen, aq_whole;
uint64_t aq_present = 0;
std::map<uint64_t, uint64_t> aq_value_queue;
struct LaterSubmit { uint64_t value = 0; };
struct QueueRun {   // (vk_replay.cpp's: the fields the code cut out reads)
    bool waiting = false;
    uint64_t value = 0;
    std::deque<LaterSubmit> later;
    bool blocked() const { return waiting || !later.empty(); }
    uint64_t oldest() const { return waiting ? value : later.front().value; }
};
std::unordered_map<uint64_t, QueueRun> qruns;
bool async_fences() { return true; }
int recorded_waits = 0;
uint64_t recorded_f = 0, recorded_timeout = 0;
int recorded_answer = 1;   // (1: done; 0: not done in the time given; -1: not known, the value not finished yet)
bool wait_recorded(uint64_t f, uint64_t timeout_ns, int* ok) {   // (the recordings' timeline: answers at once here)
    recorded_waits++, recorded_f = f, recorded_timeout = timeout_ns;
    if (recorded_answer < 0) return false;
    *ok = recorded_answer;
    return true;
}
/* FENCE_Q */
/* DONE */
/* WAIT */
int main() {
    // a queue with no submission handed over yet: every queue's fence
    q_values = 12;
    CHECK(async_fence_q(7) == 12);
    aq_last[7] = 10, aq_value_queue[10] = 7, aq_value_queue[11] = 8;
    CHECK(async_fence_q(7) == 10);
    int ok = -1;
    // a value that is no queue's submission: not here
    CHECK(!async_wait_fence(12, 1000000, &ok) && recorded_waits == 0);
    // not recorded whole: a poll is not done, a wait ends at its timeout not done
    CHECK(async_wait_fence(10, 0, &ok) && ok == 0 && recorded_waits == 0);
    CHECK(async_wait_fence(10, 20000000, &ok) && ok == 0 && recorded_waits == 0 && q_reach_waiters == 0);
    // the replay thread records queue 7 up to 10 while a thread waits: then its recording is waited for
    std::thread replay([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::lock_guard lk(q_mu);
        async_fences_done(8, 11);   // (another queue's job first: not 7's)
        async_fences_done(7, 10);
    });
    ok = -1;
    CHECK(async_wait_fence(10, 5000000000ull, &ok) && ok == 1 && recorded_waits == 1 && recorded_f == 10);
    CHECK(recorded_timeout > 0 && recorded_timeout <= 5000000000ull);   // (what is left of the caller's timeout)
    replay.join();
    // recorded whole already: straight to its recording, with no end for a wait with none
    CHECK(async_wait_fence(10, ~0ull >> 1, &ok) && ok == 1 && recorded_waits == 2);
    // its recording not done in the time given: not done, the recording's answer passed on
    recorded_answer = 0, ok = -1;
    CHECK(async_wait_fence(10, 1000000, &ok) && ok == 0 && recorded_waits == 3 && recorded_f == 10);
    // its recording not known (the value not finished yet): not waited for here (the caller's main timeline wait)
    recorded_answer = -1;
    CHECK(!async_wait_fence(10, 1000000, &ok) && recorded_waits == 4);
    recorded_answer = 1;
    // a queue stopped at a wait: recorded whole only up to before its oldest stopped submission
    {
        std::lock_guard lk(q_mu);
        qruns[7].waiting = true, qruns[7].value = 14;
        async_fences_done(7, 16);
        CHECK(aq_whole[7] == 13 && aq_whole[8] == 11);
        qruns[7].waiting = false, qruns[7].later.push_back({15});
        async_fences_done(0, 0);   // (a look between jobs)
        CHECK(aq_whole[7] == 14);
        qruns.erase(7);
        async_fences_done(0, 0);
        CHECK(aq_whole[7] == 16);
    }
    // a present handed over after queue 7's last submission (10): a value of its own and no queue (present_tagged). The
    // queue's fence is not earlier than it, as the fence of every queue's work (q_values) was before; no queue's
    // submission, so not waited for here (the main timeline)
    q_values = 17, aq_present = 17;
    CHECK(async_fence_q(7) == 17);
    CHECK(!async_wait_fence(17, 0, &ok));
    // a submission of queue 7 after the present: the queue's own fence again
    aq_last[7] = 18, aq_value_queue[18] = 7, q_values = 18;
    CHECK(async_fence_q(7) == 18);
    std::printf("PASS: a fence of one queue waits for that queue's work recorded whole, then its recording\n");
    return 0;
}
"""


def compiled(cxx, name, source):
    with tempfile.TemporaryDirectory(prefix="async-fences-") as temp:
        src = Path(temp) / (name + ".cpp")
        exe = Path(temp) / (name + ".exe")   # (the name llvm-mingw writes on Windows; any name runs on Linux)
        src.write_text(source, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit(r.stderr or "FAIL: " + name)


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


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
ATTEMPT_OFF = ((None, 0), ("0", 0), ("1", 1), ("2", 1), ("off", 0))      # (unset: off; 0 or off: off; any other value: on)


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


FENCE_STUB = r"""
static bool async_on() { return true; }
static bool per_queue_fences_off() { return false; }
typedef struct VkSemaphore_T* VkSemaphore;
#define VK_NULL_HANDLE nullptr
static VkSemaphore rec_timeline = reinterpret_cast<VkSemaphore>(1);
"""


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    a.cxx = a.cxx or default_cxx()
    check_switch_read(a.cxx, "gpu/vk/vk_replay.cpp", "bool async_fences() {", "async_fences()", "RX_VK_ASYNC_FENCES", ATTEMPT_OFF,
                      FENCE_STUB)
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    source = (FIXTURE.replace("/* FENCE_Q */", block(replay, "uint64_t async_fence_q(uint64_t queue) {"))
              .replace("/* DONE */", block(replay, "void async_fences_done(uint64_t queue, uint64_t value) {"))
              .replace("/* WAIT */", block(replay, "bool async_wait_fence(uint64_t f, uint64_t timeout_ns, int* ok) {")))
    compiled(a.cxx, "async_fences", source)

    fq = block(replay, "uint64_t fence_q(uint64_t queue) {")
    need("if (queue && async_fences() && !dump_on()) return async_fence_q(queue);" in fq, "fence_q does not give a queue's own fence")
    inner = block(replay, "int wait_inner(uint64_t f, uint64_t timeout_ns) {")
    hook = "if (async_wait_fence(f, timeout_ns, &ok)) return ok;"
    timeline_wait = "res = vkWaitSemaphores(dev.device, &wi, timeout_ns);"   # (the main timeline's wait)
    hold = "if (timeout_ns && !async_on() && blocked_n.load()) {"   # (the hold of stopped work before it)
    need(inner.count(hook) == 1 and inner.count(timeline_wait) == 1 and inner.count(hold) == 1 and
         inner.index(hook) < inner.index(hold) < inner.index(timeline_wait),
         "a fence's wait does not take its queue's path before the hold and the main timeline's wait (vkWaitSemaphores)")
    thread = block(replay, "void replay_thread_main() {")
    need("async_fences_done(0, 0);" in thread and "async_fences_done(j.kind == JOB_SUBMIT ? j.queue : 0, j.value);" in thread,
         "the replay thread does not note each job and each look at the stopped queues")
    enq = block(replay, "uint64_t enqueue(Job&& j) {")
    need("aq_last[j.queue] = j.value;" in enq and "aq_value_queue.emplace_hint(aq_value_queue.end(), j.value, j.queue);" in enq,
         "enqueue does not note a submit's queue")
    need("if (j.kind == JOB_PRESENT && async_fences()) aq_present = j.value;" in enq, "enqueue does not note a present's value")
    sw = block(replay, "bool async_fences() {")
    need('if (!env_on("RX_VK_ASYNC_FENCES")) return false;' in sw and
         "if (!async_on() || per_queue_fences_off()) {" in sw and "return on && rec_timeline != VK_NULL_HANDLE;" in sw,
         "RX_VK_ASYNC_FENCES is not off by default, or not only with RX_VK_ASYNC=1 and the recordings' timeline")
    rows = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    need('SW(RX_VK_ASYNC_FENCES, attempt, bool, "off: ' in rows, "RX_VK_ASYNC_FENCES's row is not an attempt, off when unset")
    print("PASS: RX_VK_ASYNC_FENCES")


if __name__ == "__main__":
    main()
