"""The present pacer without frame generation (gpu/vk/present_pace.h), and the game's step that follows the same line:

 - the rule, compiled with tests/present_pace_test.cpp and run on made-up frames: the game held to its cap with its
   frames ready over 6 ms of spread goes out within a millisecond of the period, the line comes earlier until the wait is
   about half the spread, a late frame moves the line, a game that cannot hold its cap stops it and one back at the cap's
   rate starts it again, a new cap or none lets it go;
 - the wiring, read from the source: the presenter thread waits for the slot after the copy's fence and before its present,
   with Frame pacing on and RX_VK_PRESENT_PACE (HOS_AB may flip it), not with frame generation or under FIFO at a cap
   the refresh holds; the host steps the game by the frame's place in its display queue (HOS_STEP_SHOWN), not with
   HOS_NO_PACING;
 - the game's wait without Threaded rendering, gpu/vk/vk_replay.cpp's present_hand_off cut out and compiled with
   stand-ins: there the game's own thread hands its present over and waits for the one before (its pacing included), and
   that wait is the one the pacer is handed with the frame (on the render thread: the job's, as before).

python -I -B tests/test_present_pace.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
failures = []

HAND_OFF = r'''
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
using VkFence = uint64_t; using VkSwapchainKHR = uint64_t;
constexpr uint64_t VK_NULL_HANDLE = 0;
struct OutputTrialFrame { uint64_t generation{}; };
struct { VkSwapchainKHR swapchain = 1; uint64_t swapchain_generation = 0; } dev;
bool present_acquire_ahead = false;
thread_local int64_t present_shown_at = 0, present_shown_wait = 0;   // (do_present's: the job's time and wait)
int64_t now_ns = 1000000000;   // (the model's clock: the wait for the present before moves it)
int64_t fps_clock() { return now_ns; }
bool render_thread = false;
bool async_on() { return render_thread; }
int64_t pace_cap_period() { return 16666666; }
constexpr int64_t kHeld = 7000000;   // (the present before still being made, its pacing's wait included: 7 ms)
@@STATE@@
void presenter_loop() {}
bool presenter_wait_idle(std::unique_lock<std::mutex>&, int = 0) {   // (the presenter makes the present before)
    if (presenter.busy) now_ns += kHeld, presenter.busy = false;
    return true;
}
@@HAND@@
int main() {
    int bad = 0;
    for (const bool rt : {false, true}) {
        render_thread = rt;
        const int64_t job_wait = rt ? 3000000 : 0;   // (the render thread's job: the game's wait at its hand-over; none without)
        for (int frame = 0; frame < 2; frame++) {   // (the first: nothing before it; the second: the first still out)
            present_shown_at = now_ns, present_shown_wait = job_wait;
            present_hand_off(frame, 13, 0, 0, {}, 0);
            const int64_t want = rt ? job_wait : frame ? kHeld : 0;
            std::printf("%s, frame %d: game_wait %.1f ms, want %.1f ms\n", rt ? "render thread" : "game's thread", frame,
                        presenter.game_wait / 1e6, want / 1e6);
            bad += presenter.game_wait != want;
        }
        presenter.busy = false;
    }
    return bad ? 1 : 0;
}
'''


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(what)


def between(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def wiring():
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    loop = between(replay, "void presenter_loop() {", "\nbool present_thread_on() {")
    check(loop.index("presenter_wait_copy(done)") < loop.index("pace_present(game_at, game_wait, pace_period);") < loop.index("vkQueuePresentKHR("),
          "the presenter waits for the slot after the copy's fence, before its present")
    pace = between(replay, "void pace_present(int64_t game_at, int64_t game_wait, int64_t period) {", "\nvoid presenter_loop() {")
    check("presenter.game_at = present_shown_at;" in replay and "presenter.game_wait = async_on() ? present_shown_wait : fps_clock() - t0;" in replay and
          "present_pace::due(pace.line, now, game_at, game_wait," in pace,
          "the line is the game's clock: each frame's game present, handed over with it")
    check("settings_now().frame_pacing" in pace and 'host->ab_value("RX_VK_PRESENT_PACE", env)' in pace,
          "pacing follows Frame pacing and RX_VK_PRESENT_PACE, live (HOS_AB)")
    check("presenter.pace_period = pace_cap_period();" in replay and "pace_cap_period()" not in pace and
          "pace_cap_period()" not in loop,
          "the period is read at the hand-over, not on the presenter thread (opts.framegen is the applier's)")
    cap = between(replay, "int64_t pace_cap_period() {", "\n}\n")
    check("framegen_on()" in cap and "VK_PRESENT_MODE_FIFO_KHR" in cap and "frame_rate_cap_now()" in cap,
          "no pacing uncapped, with frame generation, or under FIFO at a cap the refresh holds")
    vi = (ROOT / "host/nn_vi.c").read_text(encoding="utf-8")
    presented = between(vi, "void hos_vi_native_presented(", "\n}\n")
    check(presented.index("shown = shown_at[n & 15]") < presented.index("realtime_step(") and
          'const int64_t step_at = !no_pacing && hos_ab_value("HOS_STEP_SHOWN", step_shown) ? shown : now;' in presented and
          'realtime_step(step_at, cap);' in presented,
          "the host steps the game by its display queue's place (HOS_STEP_SHOWN), the call's time with HOS_NO_PACING")
    defs = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    check("SW(RX_VK_PRESENT_PACE, kill, bool," in defs and "SW(HOS_STEP_SHOWN, kill, bool," in defs,
          "both switches have their rows")


def unit(cxx, tmp):
    exe = Path(tmp, "present_pace_test")
    subprocess.run([cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-I", str(ROOT / "gpu" / "vk"),
                    str(ROOT / "tests" / "present_pace_test.cpp"), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], capture_output=True, text=True)
    print(out.stdout.strip())
    check(out.returncode == 0, "tests/present_pace_test.cpp" + (": " + out.stderr.strip() if out.stderr else ""))


def game_wait(cxx, tmp):
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    state = between(replay, "struct Presenter {", "/// The copy's fence, in 100 ms steps")
    hand = block(replay, "void present_hand_off(uint32_t index, VkFence done, uint64_t reflex_id, uint64_t antilag_id, OutputTrialFrame trial, uint64_t gate) {")
    hand = hand.replace('::mkwvk::cxx_escape::spawn_needed("presenter", presenter_loop);', "")
    src, exe = Path(tmp, "present_hand_off.cpp"), Path(tmp, "present_hand_off")
    src.write_text(HAND_OFF.replace("@@STATE@@", state).replace("@@HAND@@", hand), encoding="utf-8")
    subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", str(src), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], capture_output=True, text=True)
    print(out.stdout.strip())
    check(out.returncode == 0, "without Threaded rendering the pacer is handed the game's wait for the present before "
          "(present_hand_off); with it, the job's")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        unit(a.cxx, tmp)
        game_wait(a.cxx, tmp)
    wiring()
    print("%d failed" % len(failures) if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
