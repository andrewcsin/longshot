"""RX_VK_ASYNC_PARTS (gpu/vk/vk_replay.cpp async_catch_up, async_texels_to_guest, invalidate): with the replay on its own
thread (RX_VK_ASYNC=1), a readback of GPU results waits for the submits handed over before it to be replayed, then for the part
that writes its range back; and a texture's texels go to guest memory by a job in its place among the jobs. No game or GPU
required.

Cuts the real async_catch_up and async_texels_to_guest out of vk_replay.cpp and runs them against a stand-in hand-over queue
and a stand-in replay thread that finishes the jobs one by one:

  - nothing handed over and not done: no wait;
  - the jobs after the last submit are not waited for while nothing is stopped;
  - with a queue stopped at a wait, every job handed over before the read is (its signal or present may let it on);
  - with a queue stopped at an event stored in guest memory, the whole queue's catch-up (wait_queue_empty), and false;
  - the texels' job is handed over after what came before the read and waited for, the frame gate opened up to it.

Then reads the source: invalidate catches up with RX_VK_ASYNC_PARTS and waits for the write-back after it, the texture path
writes the texels back by the job and not under replay_mu itself, the replay thread runs that job and tells the waiters
at each job done, enqueue numbers the jobs and notes the last submit, and the switch is off by default (an attempt: =1 on)
and only with RX_VK_ASYNC=1, its row saying so. Off (unset, as the read in fresh processes shows), invalidate takes main's
path: its catch-ups and texel write-back are main's lines, each in the branch without the switch.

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
std::condition_variable q_cv, q_reached;
uint64_t q_handed = 0, q_done = 0, q_last_submit = 0, gate_upto = 0;
int q_reach_waiters = 0;
struct { int64_t demands = 0; } gate_st;
bool gate = false;
bool gate_on() { return gate; }
std::atomic<int> blocked_n{0};
std::atomic<bool> ev_wait_in_memory{false};
thread_local int64_t async_real_waits = 0;
int queue_empties = 0;
void wait_queue_empty() { queue_empties++; }
enum JobKind { JOB_SUBMIT, JOB_TEXELS_TO_GUEST };
struct Job {
    JobKind kind;
    uint64_t rb_gpu = 0, rb_size = 0;
};
std::vector<Job> handed;
uint64_t enqueue(Job&& j) {   // (vk_replay.cpp's: numbered in the order handed over)
    std::lock_guard lk(q_mu);
    handed.push_back(j);
    return ++q_handed;
}
// (the replay thread: finishes the jobs one by one, up to `allow`, while a reader waits for it, and tells the waiters at each,
// as replay_thread_main does. Only while one waits: what each case waited for is then exactly what it found done)
std::atomic<uint64_t> allow{0};
std::atomic<bool> stop{false};
void replay_stand_in() {
    while (!stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::lock_guard lk(q_mu);
        if (q_reach_waiters && q_done < allow && q_done < q_handed) {
            q_done++;
            if (q_reach_waiters) q_reached.notify_all();
        }
    }
}
/* CATCH_UP */
/* TEXELS */
int main() {
    std::thread replay(replay_stand_in);
    // nothing handed over and not done: no wait
    CHECK(async_catch_up() && async_real_waits == 0);
    // submits 1 and 2, then a present (3): the read waits for the submits, not for the present after them
    {
        std::lock_guard lk(q_mu);
        q_handed = 3, q_last_submit = 2;
    }
    allow = 3;
    CHECK(async_catch_up());
    {
        std::lock_guard lk(q_mu);
        CHECK(q_done >= 2 && q_done <= 3 && async_real_waits == 1 && q_reach_waiters == 0);
    }
    // a queue stopped at a wait: every job handed over before the read (4 and 5 are not submits)
    {
        std::lock_guard lk(q_mu);
        q_handed = 5;
    }
    blocked_n = 1;
    allow = 5;
    CHECK(async_catch_up());
    {
        std::lock_guard lk(q_mu);
        CHECK(q_done == 5 && async_real_waits == 2);
    }
    blocked_n = 0;
    // a queue stopped at an event in guest memory: the whole queue, and false
    ev_wait_in_memory = true;
    CHECK(!async_catch_up() && queue_empties == 1 && async_real_waits == 2);
    ev_wait_in_memory = false;
    // the texels' job: handed over after what came before, waited for, the frame gate opened up to it
    gate = true;
    allow = 6;
    async_texels_to_guest(0x1000, 0x200);
    {
        std::lock_guard lk(q_mu);
        CHECK(handed.size() == 1 && handed[0].kind == JOB_TEXELS_TO_GUEST && handed[0].rb_gpu == 0x1000 && handed[0].rb_size == 0x200);
        CHECK(q_done == 6 && q_handed == 6 && gate_upto == 6 && gate_st.demands == 1 && async_real_waits == 3);
    }
    stop = true;
    replay.join();
    std::printf("PASS: a readback waits for the submits before it, the stopped work's jobs too, and its texels' own job\n");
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
    need("else if (parts) async_catch_up();" in inv and "w = !behind || exact || parts;" in inv,
         "a readback with RX_VK_ASYNC_PARTS does not catch up to its place first")
    need(inv.index("else if (parts) async_catch_up();") < inv.index("wait_recorded_part(part, UINT64_MAX, &ok)"),
         "the catch-up does not come before the write-back's wait")
    need("if (parts) async_texels_to_guest(gpu, size);" in inv and "if (parts) return;" in inv and
         inv.index("if (parts) return;") < inv.rindex("texture_flush_to_guest(gpu, size);"),
         "a texture's texels with RX_VK_ASYNC_PARTS are written back on the game's thread, not by the replay thread's job")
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
    # (off, the default: main's path. The buffer readback's wait as before, w = !behind || exact (tests/test_readback_part.py
    # runs that choice with parts false); a texture's two catch-ups main's line, and its texels written back here under
    # replay_mu, after the one return the switch takes)
    need("w = !behind || exact || parts;" in inv and "if (exact) wait_queue_empty(), readback_fell_back(3);\n"
         "                    else if (parts) async_catch_up();\n                }" in inv,
         "off, a readback does not wait as main's does")
    main_catch_up = "else unforced ? sync_settle() : wait_queue_empty();"
    need(inv.count("if (parts) async_catch_up();\n        " + main_catch_up) == 1 and
         inv.count("if (parts) async_texels_to_guest(gpu, size);\n        " + main_catch_up) == 1,
         "off, a texture's catch-ups are not main's")
    need("if (parts) return;   // (written back on the replay thread: async_texels_to_guest)\n"
         "    std::lock_guard lk(replay_mu);\n    texture_flush_to_guest(gpu, size);" in inv,
         "off, a texture's texels are not written back under replay_mu on the reading thread, as main's")
    print("PASS: RX_VK_ASYNC_PARTS")


if __name__ == "__main__":
    main()
