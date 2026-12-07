"""Whether the presenter thread waits under FIFO (V-Sync On) for each present to be shown (gpu/vk/present_shown.h):

 - the rule, compiled with tests/present_shown_test.cpp and run on made-up cases: waited for at a cap the display's
   refresh holds (or with the refresh not known), with frame generation, for an output-resolution trial's frame, with
   RX_VK_PRESENT_SHOWN_WAIT=1, and where present timing does not work; not waited for uncapped or at a cap below the
   refresh, where each present asks for its time on the screen instead (=2: the rule without the asks); mailbox and
   immediate never. And a present timing record into the shown time, on a made-up clock, and records to their presents;
 - the wiring, read from the source: the rule decided at the hand-over and handed to the presenter, the presenter's wait
   kept under its block cases, present timing's records read after each present (never between the pacer's slot and the present) into the same shown times, the switch's
   row.

python -I -B tests/test_present_shown.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
failures = []


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(what)


def between(text, start, end):
    i = text.find(start)
    if i < 0:
        return ""
    j = text.find(end, i)
    return text[i:j if j >= 0 else len(text)]


def wiring():
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    give = between(replay, "OutputTrialFrame trial, uint64_t gate) {", "\n}\n")
    hand = between(replay, "void shown_hand_off(int64_t idle_t0, bool trial, bool& wait_shown, bool& ask_timing, int& wait_back) {",
                   "\n}\n")
    check("shown_hand_off(idle_t0, trial.generation != 0, presenter.wait_shown, presenter.ask_timing, presenter.wait_back);" in give
          and 0 <= give.find("presenter_wait_idle(lk)") < give.find("shown_hand_off(") and
          hand.find("hold.step(") < hand.find("shown_rule(trial)") and "wait_shown = rule.block" in hand,
          "the rule is decided at the hand-over, the presenter idle, after Hold's step, with the frame's trial, and handed over")
    rule = between(replay, "present_shown::Out shown_rule(bool trial) {", "\n}\n")
    check(all(x in rule for x in ("frame_rate_cap_now()", "display_refresh_mhz()", "framegen_on()", "timing_works_now()",
                                  "dev.swap_mode == VK_PRESENT_MODE_FIFO_KHR", "present_shown::decide(in)")),
          "the rule reads the cap, the refresh, frame generation, present timing and the present mode")
    loop = between(replay, "void presenter_loop() {", "\nbool present_thread_on() {")
    check("const bool wait_shown = wait_for_present && dev.swap_mode == VK_PRESENT_MODE_FIFO_KHR && wait_shown_rule;" in loop and
          "wait_for_present(dev.device, sc, wait_id, 20000000ull)" in loop and "recent_ids[wait_back - 1] : id;" in loop,
          "under FIFO the presenter waits (with a limit) for its present to be shown where the rule asks it")
    check(loop.find("timing_read(sc, keep_shown") > loop.find("wait_for_present(dev.device, sc, wait_id") > loop.find("vkQueuePresentKHR(") >= 0,
          "present timing's records are read after each present")
    check("timing_swapchain(generation);" in loop and loop.find("timing_swapchain(generation);") < loop.find("timing_read("),
          "a new swapchain drops the old one's asks before any read")
    read = between(replay, "void timing_read(VkSwapchainKHR sc, bool keep, double& sum, int& n) {", "\n}\n")
    check("shown_queue.put(" in read and "shown_count.fetch_add(1)" in read and "present_shown::shown_of(" in read and
          "VK_PAST_PRESENTATION_TIMING_ALLOW_OUT_OF_ORDER_RESULTS_BIT_EXT" in read and "present_shown::age_out(" in read,
          "present timing's records give the frame trace's and the perf summary's shown times, as the wait does")
    check("VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT" in loop and "pi.pNext = pid2.pNext, asked = false;" in loop and
          "kTimingProbation" in loop,
          "a full timing queue makes the present again without its ask; no record for a swapchain's first asks puts it back on the wait")
    defs = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    check("SW(RX_VK_PRESENT_SHOWN_WAIT, kill, enum," in defs, "the switch has its row")


def unit(cxx, tmp):
    if not (ROOT / "gpu/vk/present_shown.h").exists():
        check(False, "gpu/vk/present_shown.h is missing: the presenter always waits under FIFO, uncapped too")
        return
    exe = Path(tmp, "present_shown_test")
    built = subprocess.run([cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-I", str(ROOT / "gpu" / "vk"),
                            str(ROOT / "tests" / "present_shown_test.cpp"), "-o", str(exe)], capture_output=True, text=True)
    if built.returncode:
        check(False, "tests/present_shown_test.cpp does not compile: " + (built.stderr or built.stdout).strip()[:2000])
        return
    out = subprocess.run([str(exe)], capture_output=True, text=True)
    print(out.stdout.strip())
    check(out.returncode == 0, "tests/present_shown_test.cpp" + (": " + out.stderr.strip() if out.stderr else ""))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        unit(a.cxx, tmp)
    wiring()
    print("%d failed" % len(failures) if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
