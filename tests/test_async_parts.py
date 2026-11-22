"""RX_VK_ASYNC_PARTS (gpu/vk/vk_replay.cpp async_catch_up, async_texels_to_guest, invalidate): with the replay on its own
thread (RX_VK_ASYNC=1), a readback over a texture's storage waits for the submits handed over before it to be replayed, not
for the whole queue, and the texture's texels go to guest memory by a job in its place among the jobs, not under replay_mu on
the reading thread; a buffer readback is main's. No game or GPU required.

Cuts the real async_catch_up and async_texels_to_guest out of vk_replay.cpp and runs them against a stand-in hand-over queue,
a stand-in replay thread that finishes the jobs one by one on its own, waiter or not, telling the waiters as
replay_thread_main does, and the render thread's wait_queue_empty (every job handed over before it done; it takes q_mu):

  - nothing handed over and not done: no wait;
  - the jobs after the last submit are not waited for while nothing is stopped; jobs finished while nobody waited: no wait;
  - with a queue stopped at a wait, every job handed over before the read is (its signal or present may let it on);
  - with a queue stopped at an event stored in guest memory, the whole queue's catch-up (wait_queue_empty), and false;
  - the texels' job is handed over after what came before the read and waited for, the frame gate opened up to it; a
    wakeup for a job before it does not end its wait; done at its hand-over, before its reader looks, it is not waited for;
  - reads racing the replay end, each after its own work (a watchdog fails a wait that does not end).

Then cuts two parts of invalidate and runs them: the texture-storage path (with RX_VK_ASYNC_PARTS the texels go by the job,
the reading thread waits for no queue and takes no replay_mu; off, main's: the whole queue, then the texels under
replay_mu), and the buffer readback's catch-up (main's, on or off: none on the render thread, not counted as a wait).

Then reads the source: the replay thread runs the texels' job and tells the waiters at each job done, enqueue numbers the
jobs and notes the last submit, and the switch is off by default (an attempt: =1 on) and only with RX_VK_ASYNC=1, its row
saying so.

python -I -B tests/test_async_parts.py [--cxx g++]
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
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
// (the hand-over queue's state, as vk_replay.cpp has it; q_mu guards it)
std::mutex q_mu;
std::condition_variable q_cv, q_reached, q_idle;
uint64_t q_handed = 0, q_done = 0, q_last_submit = 0, gate_upto = 0;
int q_reach_waiters = 0;
struct { int64_t demands = 0; } gate_st;
bool gate = false;
bool gate_on() { return gate; }
std::atomic<int> blocked_n{0};
std::atomic<bool> ev_wait_in_memory{false};
thread_local int64_t async_real_waits = 0;   // (a counter of vk_replay.cpp's the cut code adds to)
// (the render thread's wait_queue_empty, as vk_replay.cpp's: every job handed over before the call done, nothing forced; it
// takes q_mu itself)
int queue_empties = 0;
void wait_queue_empty() {
    std::unique_lock lk(q_mu);
    queue_empties++;
    const uint64_t upto = q_handed;
    q_idle.wait(lk, [upto] { return q_done >= upto; });
}
enum JobKind { JOB_SUBMIT, JOB_OTHER, JOB_TEXELS_TO_GUEST };
struct Job {
    JobKind kind;
    uint64_t rb_gpu = 0, rb_size = 0;
};
std::vector<Job> handed;
// (the replay thread: on its own, it finishes the jobs handed over one by one up to `allow`, whether a reader waits or not,
// and at each tells the waiters as replay_thread_main does: q_done moved, q_idle always, q_reached while one waits.
// step_us: its time a job, 0 a yield)
std::atomic<uint64_t> allow{0};
std::atomic<int> step_us{0};
std::atomic<bool> stop{false}, done_at_hand_over{false};
void job_done() {   // (q_mu held)
    q_done++;
    q_idle.notify_all();
    if (q_reach_waiters) q_reached.notify_all();
}
void replay_stand_in() {
    while (!stop) {
        if (step_us) std::this_thread::sleep_for(std::chrono::microseconds(step_us.load()));
        else std::this_thread::yield();
        std::lock_guard lk(q_mu);
        if (q_done < allow && q_done < q_handed) job_done();
    }
}
uint64_t hand_over(JobKind kind, int n = 1) {   // (the game's threads: submits and other jobs, numbered as enqueue numbers them)
    std::lock_guard lk(q_mu);
    for (int i = 0; i < n; i++) {
        handed.push_back({kind});
        q_handed++;
        if (kind == JOB_SUBMIT) q_last_submit = q_handed;
    }
    return q_handed;
}
uint64_t enqueue(Job&& j) {   // (vk_replay.cpp's: numbered in the order handed over)
    std::lock_guard lk(q_mu);
    handed.push_back(j);
    const uint64_t seq = ++q_handed;
    // (the replay thread takes the job and is done with it before its reader looks: no waiter is told)
    if (done_at_hand_over)
        while (q_done < seq) job_done();
    return seq;
}
uint64_t done_now() {
    std::lock_guard lk(q_mu);
    return q_done;
}
void until_done(uint64_t n) {
    while (done_now() < n) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
std::atomic<bool> finished{false};
void watchdog() {   // (a wait that does not end: a lost wakeup, a lock taken twice, or a wait for work never done)
    for (int i = 0; i < 3000 && !finished; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (finished) return;
    std::fprintf(stderr, "FAIL: a wait did not end in 30 s (a lost wakeup, a lock taken twice, or a wait for work never done)\n");
    std::fflush(stderr);
    std::_Exit(1);
}
/* CATCH_UP */
/* TEXELS */
int main() {
    std::thread(watchdog).detach();
    std::thread replay(replay_stand_in);
    // nothing handed over and not done: no wait (the replay may finish nothing: allow 0)
    CHECK(async_catch_up());
    // submits 1 and 2, then a present (3): the read waits for the submits, not for the present after them (the replay may
    // finish the submits only: a wait for 3 would not end)
    CHECK(hand_over(JOB_SUBMIT, 2) == 2 && hand_over(JOB_OTHER) == 3);
    allow = 2;
    CHECK(async_catch_up() && done_now() == 2);
    // finished while nobody waited (no waiter told): nothing to wait for
    allow = 3;
    until_done(3);
    CHECK(async_catch_up() && done_now() == 3);
    // a queue stopped at a wait: every job handed over before the read (4 and 5 are not submits)
    CHECK(hand_over(JOB_OTHER, 2) == 5);
    blocked_n = 1;
    allow = 5;
    CHECK(async_catch_up() && done_now() == 5);
    blocked_n = 0;
    // a queue stopped at an event in guest memory: its submits, then the whole queue (the submit 6 and the job 7), and false
    CHECK(hand_over(JOB_SUBMIT) == 6 && hand_over(JOB_OTHER) == 7);
    ev_wait_in_memory = true;
    allow = 7;
    CHECK(!async_catch_up() && queue_empties == 1 && done_now() == 7);
    ev_wait_in_memory = false;
    // the texels' job: handed over after what came before, waited for, the frame gate opened up to it
    gate = true;
    allow = 8;
    async_texels_to_guest(0x1000, 0x200);
    {
        std::lock_guard lk(q_mu);
        CHECK(handed.back().kind == JOB_TEXELS_TO_GUEST && handed.back().rb_gpu == 0x1000 && handed.back().rb_size == 0x200);
        CHECK(q_done == 8 && q_handed == 8 && gate_upto == 8 && gate_st.demands == 1 && q_reach_waiters == 0);
    }
    gate = false;
    // two jobs after the last submit (9, 10), then the texels' job (11), the replay 20 ms a job: the catch-up does not wait for
    // 9 and 10, the texels' wait does, and the wakeups at 9 and 10 do not end it
    CHECK(hand_over(JOB_OTHER, 2) == 10);
    step_us = 20000;
    allow = 11;
    async_texels_to_guest(0x2000, 0x100);
    CHECK(done_now() == 11);
    step_us = 0;
    // the texels' job done at its hand-over, before its reader looks again: not waited for, no demand on the frame gate
    gate = true;
    done_at_hand_over = true;
    allow = 12;
    async_texels_to_guest(0x3000, 0x100);
    {
        std::lock_guard lk(q_mu);
        CHECK(q_done == 12 && gate_upto == 8 && gate_st.demands == 1 && q_reach_waiters == 0);
    }
    done_at_hand_over = false;
    gate = false;
    // reads racing the replay, which runs on its own: each ends, after its own work
    allow = ~0ull;
    for (int i = 0; i < 200; i++) {
        const uint64_t s = hand_over(JOB_SUBMIT);
        CHECK(async_catch_up() && done_now() >= s);
        async_texels_to_guest(0x4000, 0x100);
        CHECK(done_now() >= s + 1);
    }
    stop = true;
    replay.join();
    finished = true;
    std::printf("PASS: a readback waits for the submits before it, the stopped work's jobs too, and its texels' own job\n");
    return 0;
}
"""

# (invalidate's texture-storage path, cut from the source after its own reads of the switch and of unforced, run against
# counting stand-ins: what it waits for, on which thread the texels are written back, and whether it takes replay_mu)
TAIL_FIXTURE = r"""
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
bool parts = false, unforced = false;   // (invalidate's, read before the cut: RX_VK_ASYNC_PARTS; the render thread is not unforced)
bool written = false, written_after = false;
int written_asks = 0, catch_ups = 0, settles = 0, empties = 0, texels_jobs = 0, flushes = 0, flushes_locked = 0, locks = 0;
bool texture_gpu_written_in(uint64_t, uint64_t) { return written_asks++ ? written_after : written; }
bool replay_behind() { return true; }
bool tex_pages_any(uint64_t, uint64_t) { return true; }
bool tex_live_any(uint64_t, uint64_t) { return true; }
bool async_on() { return true; }
void readback_fell_back(int = 0) {}
void logf(const char*, ...) {}
bool async_catch_up() { catch_ups++; return true; }
void sync_settle() { settles++; }
void wait_queue_empty() { empties++; }
void async_texels_to_guest(uint64_t, uint64_t) { texels_jobs++; }
struct ReplayMu {
    bool held = false;
    void lock() { held = true, locks++; }
    void unlock() { held = false; }
} replay_mu;
int texture_flush_to_guest(uint64_t, uint64_t) { flushes++, flushes_locked += replay_mu.held; return 0; }
void texture_tail(uint64_t gpu, uint64_t size) {
/* TAIL */
}
void run(bool p, bool w, bool w_after) {
    parts = p, written = w, written_after = w_after;
    written_asks = catch_ups = settles = empties = texels_jobs = flushes = flushes_locked = locks = 0;
    texture_tail(0x1000, 0x100);
}
int main() {
    // RX_VK_ASYNC_PARTS, textures the GPU wrote there: the texels by the replay thread's job; the reading thread waits for no
    // queue and takes no replay_mu
    run(true, true, true);
    CHECK(texels_jobs == 1 && catch_ups == 0 && empties == 0 && settles == 0 && locks == 0 && flushes == 0);
    // none written yet, the replay behind: caught up to the read's place first, then the job
    run(true, false, true);
    CHECK(catch_ups == 1 && texels_jobs == 1 && empties == 0 && locks == 0 && flushes == 0);
    // still none after the catch-up: nothing to write back
    run(true, false, false);
    CHECK(catch_ups == 1 && texels_jobs == 0 && locks == 0 && flushes == 0);
    // off, main's: the whole queue twice (the render thread is not unforced), then the texels here, under replay_mu
    run(false, false, true);
    CHECK(empties == 2 && catch_ups == 0 && texels_jobs == 0 && settles == 0 && flushes == 1 && flushes_locked == 1);
    std::printf("PASS: a readback over a texture's storage: the texels by the replay thread's job, or main's way when off\n");
    return 0;
}
"""

# (invalidate's buffer readback: its catch-up before the write-back's wait, cut from the source and run with invalidate's own
# values as stand-ins. On the render thread main has none there (the comment above it: catching up held the game's job
# threads for the replay of the frame, 7.5-11 ms a readback in the Market), and RX_VK_ASYNC_PARTS adds none)
BUFFER_FIXTURE = r"""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
// (invalidate's, read before the cut: the replay behind at the read, RX_VK_READBACK_NO_CATCHUP, the render thread, not
// forced, RX_VK_READBACK_EXACT, RX_VK_ASYNC_PARTS; and whether the read counts as one that waited)
bool behind0 = true, no_catchup = false, behind = true, unforced = true, exact = false, parts = true, w = false;
std::atomic<int64_t> settled{0};
int empties = 0, catch_ups = 0, settle_looks = 0, fell_back = 0;
void wait_queue_empty() { empties++; }
bool async_catch_up() { catch_ups++; return true; }
bool sync_settle_met() { settle_looks++; return true; }
void readback_fell_back(int = 0) { fell_back++; }
void buffer_catch_up() {
    /* CATCH_UP */
}
void run(bool render_thread, bool not_forced, bool exact_range, bool parts_on) {
    behind = render_thread, unforced = not_forced, exact = exact_range, parts = parts_on, w = false;
    empties = catch_ups = settle_looks = fell_back = 0;
    buffer_catch_up();
}
int main() {
    // the render thread, a buffer range with a write-back (OoT's exposure meter), RX_VK_ASYNC_PARTS on: no catch-up, no wait
    // for the queue, not counted as a wait: main's (the write-backs recorded so far are waited for after this, by part)
    run(true, true, false, true);
    CHECK(catch_ups == 0 && empties == 0 && settle_looks == 0 && !w);
    // off: the same
    run(true, true, false, false);
    CHECK(catch_ups == 0 && empties == 0 && settle_looks == 0 && !w);
    // RX_VK_READBACK_EXACT (a test): the whole queue, either way
    run(true, true, true, true);
    CHECK(empties == 1 && fell_back == 1 && catch_ups == 0 && w);
    // the submitting thread: a look at the stopped queues; forced (a dump, RX_VK_PER_QUEUE_FENCES=0): the whole queue
    run(false, true, false, false);
    CHECK(settle_looks == 1 && empties == 0 && catch_ups == 0 && w);
    run(false, false, false, false);
    CHECK(empties == 1 && settle_looks == 0 && catch_ups == 0 && w);
    std::printf("PASS: a buffer readback catches up as main's does, RX_VK_ASYNC_PARTS on or off\n");
    return 0;
}
"""


def compiled(cxx, name, source):
    with tempfile.TemporaryDirectory(prefix="async-parts-") as temp:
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


ASYNC_STUB = "static bool async_on() { return true; }\nstatic bool per_queue_fences_off() { return false; }\n"


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    a.cxx = a.cxx or default_cxx()
    check_switch_read(a.cxx, "gpu/vk/vk_replay.cpp", "bool async_parts() {", "async_parts()", "RX_VK_ASYNC_PARTS", ATTEMPT_OFF,
                      ASYNC_STUB)
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    source = (FIXTURE.replace("/* CATCH_UP */", block(replay, "bool async_catch_up() {"))
              .replace("/* TEXELS */", block(replay, "void async_texels_to_guest(uint64_t gpu, uint64_t size) {")))
    compiled(a.cxx, "async_parts", source)

    inv = block(replay, "void invalidate(uint64_t gpu, uint64_t size) {")
    need("const bool parts = async_parts() && !dump_on();" in inv, "invalidate does not read RX_VK_ASYNC_PARTS")
    # (its buffer readback's catch-up, run: main's, RX_VK_ASYNC_PARTS on or off)
    compiled(a.cxx, "async_parts_buffer", BUFFER_FIXTURE.replace("/* CATCH_UP */", block(inv, "if (behind0 && !no_catchup) {")))
    # (its texture-storage path, from its first look at the textures there to its end, run: RX_VK_ASYNC_PARTS's way and main's)
    tail_at = "\n    if (!texture_gpu_written_in(gpu, size)) {\n"
    need(inv.count(tail_at) == 1, "invalidate's texture-storage path is not where it was")
    compiled(a.cxx, "async_parts_texture", TAIL_FIXTURE.replace("/* TAIL */", inv[inv.index(tail_at):inv.rindex("}")]))
    thread = block(replay, "void replay_thread_main() {")
    need("case JOB_TEXELS_TO_GUEST: {" in thread and "texture_flush_to_guest(j.rb_gpu, j.rb_size);" in thread,
         "the replay thread does not write the texels back at their job")
    done = thread[thread.rindex("q_done++;"):]
    need("if (q_reach_waiters) q_reached.notify_all();" in done[:300], "a job done does not tell async_catch_up's waiters")
    enq = block(replay, "uint64_t enqueue(Job&& j) {")
    need("const uint64_t seq = j.seq = ++q_handed;" in enq and "if (j.kind == JOB_SUBMIT) q_last_submit = seq;" in enq and
         "return seq;" in enq, "enqueue does not number the jobs or note the last submit")
    sw = block(replay, "bool async_parts() {")
    need('if (!env_on("RX_VK_ASYNC_PARTS")) return false;' in sw and
         "if (!async_on() || per_queue_fences_off()) {" in sw, "RX_VK_ASYNC_PARTS is not off by default, or not only with RX_VK_ASYNC=1")
    rows = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    need('SW(RX_VK_ASYNC_PARTS, attempt, bool, "off: ' in rows, "RX_VK_ASYNC_PARTS's row is not an attempt, off when unset")
    print("PASS: RX_VK_ASYNC_PARTS")


if __name__ == "__main__":
    main()
