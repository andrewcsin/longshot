"""RX_VK_PRESENT_UNLOCKED (gpu/vk/vk_replay.cpp present_order_release, present, present_image): with the replay on the
submitting thread, the present lets the replay's order lock (sync_order_mu) and the replay's core (ReplayPin) go once the
frame's copy into the window is on the queue, instead of holding both over the hand-over to the presenter and the frame's
pacing wait after it (Reflex's sleep, Anti-Lag's input wait). No game or GPU required.

Compiles the real ReplayPin, present_unlocked_on and present_order_release, cut from vk_replay.cpp, with stand-ins for the
affinity calls, and runs present()'s hold of them:

  - let go: the order lock is free to another thread at once, the thread's processors are back as they were, and the
    scope's end neither unlocks nor restores again;
  - not let go (no copy made: no window, a deferred copy): both held until the scope ends, as before;
  - a pin inside another (a submit's replay inside its capture's) keeps the core until the outer one ends;
  - RX_VK_PRESENT_UNLOCKED=0: nothing is handed over, both held until the scope ends.

Then reads the source: present() hands its hold to the release behind the switch and clears the pointers before its hold
ends; present_image lets go after the copy's submit and a deferred copy's return, and before the present itself; nothing
else lets go; vk_reflex.cpp's sleep leaves the frame unmarked until it wakes.

python -I -B tests/test_present_unlocked.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402
import srccut   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using DWORD_PTR = uint64_t;
int GetCurrentThread() { return 0; }
DWORD_PTR affinity = 0xff;   // (the thread's processors)
int affinity_sets = 0;
DWORD_PTR SetThreadAffinityMask(int, DWORD_PTR m) { const DWORD_PTR was = affinity; affinity = m; affinity_sets++; return was; }
unsigned long GetLastError() { return 0; }   // (ReplayPin's log line when the mask is refused)
bool async_on() { return false; }
uint64_t replay_pin_mask() { return 0x80; }
bool switch_on = true;
bool env_on_or(const char* name, int) { CHECK(!std::strcmp(name, "RX_VK_PRESENT_UNLOCKED")); return switch_on; }
void logf(const char*, ...) {}
std::mutex sync_order_mu;
/* CUT */
bool free_to_another() {   // (another thread can take the order lock now)
    bool got = false;
    std::thread([&] { if (sync_order_mu.try_lock()) got = true, sync_order_mu.unlock(); }).join();
    return got;
}
/// present()'s hold, as it is in the source: the order lock, the pin, the pointers cleared first at the scope's end
template <class F>
void present_like(F&& image) {
    std::unique_lock order(sync_order_mu);
    ReplayPin pin;
    struct LetGo {
        ~LetGo() { present_order = nullptr, present_pin = nullptr; }
    } let_go;
    if (present_unlocked_on()) present_order = &order, present_pin = &pin;
    image();
}
int main() {
    /* MAIN */
    return 0;
}
"""

ON = r"""
    // the copy is on the queue: let go there; the rest of the present runs without the lock or the core
    present_like([] {
        CHECK(!free_to_another() && affinity == 0x80);
        present_order_release();
        CHECK(free_to_another() && affinity == 0xff && affinity_sets == 2);
        present_order_release();   // (once only)
        CHECK(affinity_sets == 2);
    });
    CHECK(free_to_another() && affinity == 0xff && affinity_sets == 2 && !present_order && !present_pin);
    // no copy made (no window, a deferred copy): both held until the scope ends
    present_like([] { CHECK(!free_to_another() && affinity == 0x80); });
    CHECK(free_to_another() && affinity == 0xff && affinity_sets == 4 && !present_order);
    // a pin inside another: the inner one let go keeps the core until the outer one ends
    {
        ReplayPin outer;
        present_like([] {
            present_order_release();
            CHECK(free_to_another() && affinity == 0x80);
        });
        CHECK(affinity == 0x80);
    }
    CHECK(affinity == 0xff);
    // a release with nothing handed over: nothing
    present_order_release();
    std::printf("PASS: the present lets the order lock and the core go once, at the copy\n");
"""

OFF = r"""
    switch_on = false;
    present_like([] {
        present_order_release();
        CHECK(!free_to_another() && affinity == 0x80);
    });
    CHECK(free_to_another() && affinity == 0xff);
    std::printf("PASS: RX_VK_PRESENT_UNLOCKED=0 holds both until the present returns\n");
"""


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def compiled(cxx, name, source):
    with tempfile.TemporaryDirectory(prefix="present-unlocked-") as temp:
        src = Path(temp) / (name + ".cpp")
        exe = Path(temp) / (name + ".exe")   # (the name llvm-mingw writes on Windows; any name runs on Linux)
        src.write_text(source, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit(r.stderr or "FAIL: " + name)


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
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    a.cxx = a.cxx or default_cxx()
    check_switch_read(a.cxx, "gpu/vk/vk_replay.cpp", "bool present_unlocked_on() {", "present_unlocked_on()", "RX_VK_PRESENT_UNLOCKED", KILL_ON)
    vk = ROOT / "gpu" / "vk"
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    reflex = (vk / "vk_reflex.cpp").read_text(encoding="utf-8")

    cut = between(replay, "thread_local int replay_pin_depth = 0;", "\n/// A submission's command buffers from command buffer cb")
    for name, main_body in (("present_unlocked", ON), ("present_unlocked_off", OFF)):
        compiled(a.cxx, name, FIXTURE.replace("/* CUT */", cut).replace("/* MAIN */", main_body))

    present = block(replay, "void present_tagged(const nvn_tex* t, const int crop[4], uint64_t generation) {")
    hold = "if (present_unlocked_on()) present_order = &order, present_pin = &pin;"
    need("std::unique_lock order(sync_order_mu);" in present and hold in present,
         "present() does not hand its hold of sync_order_mu to present_order_release behind the switch")
    need(present.index("std::unique_lock order(sync_order_mu);") < present.index("ReplayPin pin;") < present.index("} let_go;")
         < present.index(hold) < present.index("drain(0);"),
         "present()'s pointers must be cleared before its hold ends, and handed over before the frame's last replays")
    need(replay.count("present_order = &order") == 1 and replay.count("present_order_release();") == 1,
         "the order lock is handed over, or let go, somewhere else than present() and present_image")
    image = block(replay, "void present_image_with_trial(VkImage src, uint32_t sw, uint32_t sh, const int crop[4], VkImageView view, "
                          "bool source_srgb, bool allow_scale, OutputTrialSource trial) {")
    submit, defer, let_go, out = (image.index(x) for x in ("res = submit_or_retry(si, f.done);", "if (present_defer_into) {",
                                                           "present_order_release();", "present_out(index, qk, trial, preview_path);"))
    need(submit < defer < let_go < out, "the order lock must be let go after the frame's copy is submitted (and after a deferred "
         "copy has returned), and before the present")
    need("sync_order_mu" not in block(replay, "static bool present_out(uint32_t index, std::unique_lock<decltype(dev.present_mu)>& qk, "
                                              "OutputTrialSource trial, bool preview_path) {"),
         "present_out takes the replay's order lock: it runs without it now")
    sleep = block(reflex, "void reflex_sleep() {", where="gpu/vk/vk_reflex.cpp")
    asleep = "if (r.sleep(dev.device, r.swapchain, &s) != VK_SUCCESS) return;"
    need(asleep in sleep and "r.frame_marked = false;" in sleep[sleep.index(asleep):sleep.index("vkWaitSemaphores")],
         "Reflex's sleep no longer leaves the frame unmarked until it wakes: the other thread's submits meanwhile are the next frame's")
    print("PASS: RX_VK_PRESENT_UNLOCKED")


if __name__ == "__main__":
    main()
