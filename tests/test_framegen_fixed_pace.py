"""A fixed frame generation multiplier's frames at their times on the game's own timeline wherever the swapchain does not
wait for a refresh (V-Sync Off), whatever Frame pacing says.

With Frame pacing Off (its default) the display thread presented a set's frames as they came: within a millisecond of
each other at V-Sync Off, so the screen showed the game's frame and hardly the made ones, and DLSS Frame Gen 3x looked like
the game's own frame rate. The real fixed_dues, pace_lead, pace_delay and fixed_on_timeline of gpu/vk/vk_framegen.cpp:

- each shown frame of a 3x set is shown as far after the one before as its picture is after the one before's, across
  sets too, with the game's frames 15.5 to 22 ms apart (as at ~55 fps);
- the display loop, modelled: sets made at the game's times, their frames done 12 ms after their game frame (DLAA at
  5120x2160), shown one after the other at their times, each set's need fed back when it is shown. The GPU's delay settles
  without running away, every frame is then shown on time and 4 to 9 ms after the one before (never two together), a
  long game frame (60 ms) does not raise it, and it comes back down once the GPU has room;
- the delay never passes a game frame, and a hitch leaves it;
- only a set with its times on a swapchain that is not FIFO is shown at them, and RX_VK_FG_TIMELINE=0 turns it off.

The text checks: every fixed set with a frame before (blend) and a made frame gets its times, whatever Frame pacing says;
display_main decides from the swapchain's mode, presents such a set ahead, takes the next one early (its copies before
the game's next frame; looked for every 2 ms of a wait) where the swapchain holds both sets' images, and feeds back only a set whose first copy it waited
for and that did not follow a long game frame. vk_main.cpp asks for two sets' images where the swapchain does not wait.
python -I -B tests/test_framegen_fixed_pace.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

PREFIX = r'''#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
'''

MAIN = r'''
/* The display loop as display_main runs it for sets on the timeline, presented ahead and taken early: set i's game frame
   comes at now, its first copy is done gpu ns later (its copies went to the GPU when it came, their end seen while the set
   before was shown); the display thread shows the sets in order, each frame at its time or as soon as it can, and feeds
   each set's need back once its first copy is done, unless it followed a long game frame. r.extra: the GPU's delay at the
   end; r.shown and r.due: every present's time and its due time (the first set left out) */
struct Run { int64_t extra; int n; int64_t shown[4096]; int64_t due[4096]; };
static void run(const int64_t* gaps, int sets, int64_t gpu, int made, Run& r, int64_t start_extra = 0) {
    int64_t last = 0, game_ns = 0, extra = start_extra, display = 0;
    r.n = 0;
    for (int i = 0; i < sets; i++) {
        const int64_t now = last + gaps[i];
        if (last && gaps[i] <= 100000000) game_ns = game_ns ? (game_ns * 7 + gaps[i]) / 8 : gaps[i];   /* framegen_record */
        int64_t due[8];
        const int64_t set_extra = extra;
        fixed_dues(last, now, made, pace_lead(game_ns, made) + set_extra, due);
        const int64_t copied = now + gpu;                              /* its first copy done */
        if (i > 0 && gaps[i] * 2 <= game_ns * 3)
            extra = pace_delay(extra, set_extra + (copied - due[0]) + 1000000, game_ns);
        int64_t t = std::max(copied, display);                         /* shown once the set before was */
        for (int k = 0; k <= made; k++) {
            t = std::max(t, due[k]);
            if (i > 0 && r.n < 4096) r.due[r.n] = due[k], r.shown[r.n++] = t;
        }
        display = t;
        last = now;
    }
    r.extra = extra;
}

int main() {
    const int64_t ms = 1000000;
    /* the game's frames 15.5 to 22 ms apart, 3x: two made frames and the game's a set */
    const int64_t gaps[] = {16 * ms, 22 * ms, 15500000, 19 * ms, 21 * ms, 17 * ms, 22 * ms, 16 * ms};
    int64_t last = 1000 * ms, prev_due = 0, prev_content = 0;
    const int64_t delay = 13 * ms;
    for (int64_t g : gaps) {
        const int64_t now = last + g;
        int64_t due[8];
        fixed_dues(last, now, 2, delay, due);
        CHECK(due[2] == now + delay);                                  /* the game's frame one delay after it came */
        for (int k = 0; k < 3; k++) {
            const int64_t content = last + g * (k + 1) / 3;            /* where frame k's picture is between the two */
            CHECK(due[k] - content == delay);                          /* shown a fixed time after its picture */
            if (prev_due) {
                const int64_t shown = due[k] - prev_due, moved = content - prev_content;
                CHECK(shown == moved);                                 /* each shown frame moves as far as its time */
                CHECK(shown >= 5 * ms && shown <= 8 * ms);             /* a third of 15.5 to 22 ms: never together */
            }
            prev_due = due[k], prev_content = content;
        }
        last = now;
    }
    int64_t due[8];
    fixed_dues(0, 30 * ms, 1, 0, due);                                 /* 2x: the midpoint, then the game's frame */
    CHECK(due[0] == 15 * ms && due[1] == 30 * ms);
    fixed_dues(0, 40 * ms, 3, 5 * ms, due);                            /* 4x: quarters */
    CHECK(due[0] == 15 * ms && due[1] == 25 * ms && due[2] == 35 * ms && due[3] == 45 * ms);

    /* the lead: at the game's own frame time the set's first frame is due when its game frame came, no earlier */
    CHECK(pace_lead(18 * ms, 2) == 12 * ms && pace_lead(18 * ms, 1) == 9 * ms && pace_lead(20 * ms, 3) == 15 * ms);
    CHECK(pace_lead(18 * ms, 0) == 0);
    for (int made = 1; made <= 3; made++) {
        const int64_t frame = 18 * ms, now = 500 * ms;
        fixed_dues(now - frame, now, made, pace_lead(frame, made), due);
        CHECK(due[0] == now);
        int64_t next[8];                                                /* the next set, a game frame later */
        fixed_dues(now, now + frame, made, pace_lead(frame, made), next);
        CHECK(next[0] - due[made] == frame / (made + 1));               /* its first frame one step after this game frame */
    }

    /* the display loop: 600 sets at 15.5 to 22 ms (~55 fps), 3x, frames done 12 ms after their game frame */
    static int64_t g600[600];
    for (int i = 0; i < 600; i++) g600[i] = gaps[i % 8];
    static Run r;
    run(g600, 600, 12 * ms, 2, r);
    CHECK(r.extra >= 13 * ms && r.extra <= 16 * ms);   /* settled: the GPU's 12 ms, 1 to spare, the frames' unevenness */
    int late = 0, together = 0, apart = 0;
    for (int i = 300; i < r.n; i++) {                                    /* the second half, settled */
        late += r.shown[i] > r.due[i] + 1000000;
        const int64_t d = r.shown[i] - r.shown[i - 1];
        together += d < 4 * ms;
        apart += d > 9 * ms;
    }
    CHECK(late == 0);                                                    /* every frame on time */
    CHECK(together == 0 && apart == 0);                                  /* 4 to 9 ms apart: never two together */
    const int64_t settled = r.extra;
    run(g600, 600, 30 * ms, 2, r);                                       /* a GPU slower than a game frame */
    CHECK(r.extra <= 22 * ms);                                           /* held to a game frame (the smoothed ~18.5 ms) */
    /* a long game frame (60 ms) among them: the sets after it do not raise the delay */
    static int64_t hitch[600];
    for (int i = 0; i < 600; i++) hitch[i] = i == 400 ? 60 * ms : g600[i];
    run(hitch, 600, 12 * ms, 2, r);
    CHECK(r.extra <= settled + ms);
    /* the GPU with room again: the delay comes back down */
    run(g600, 600, 2 * ms, 2, r, settled);
    CHECK(r.extra <= 5 * ms);                                            /* 2 ms, 1 to spare, the unevenness */

    /* the delay's limits: never past a game frame, a hitch (a need past four frames) leaves it, no frame time yet leaves it */
    const int64_t frame = 18 * ms;
    int64_t big = 0;
    for (int i = 0; i < 40; i++) big = pace_delay(big, 3 * frame, frame);
    CHECK(big == frame);
    CHECK(pace_delay(5 * ms, 100 * ms, frame) == 5 * ms);
    CHECK(pace_delay(5 * ms, 9 * ms, 0) == 5 * ms);
    CHECK(pace_delay(0, -10 * ms, frame) == 0);                          /* early with none: none */
    CHECK(pace_delay(8 * ms, 12 * ms, frame) == 10 * ms);                /* up by half of what is missing */
    CHECK(pace_delay(8 * ms, 0, frame) == 7500000);                      /* down by a sixteenth of what is over */

    /* where a set is shown at its times: with them, on a swapchain that is not FIFO, unless RX_VK_FG_TIMELINE=0 */
    CHECK(fixed_on_timeline(true, false, false));
    CHECK(!fixed_on_timeline(true, true, false));                        /* V-Sync On: FIFO shows one a refresh */
    CHECK(!fixed_on_timeline(true, false, true));                        /* RX_VK_FG_TIMELINE=0 */
    CHECK(!fixed_on_timeline(false, false, false));                      /* no times: the first set, a hitch, no made frame */
    std::printf("PASS: a fixed multiplier's frames go out at their own times at V-Sync Off, and wait only as the GPU asks\n");
}
'''


def check_sources(source, main_cpp):
    record = block(source, "bool framegen_record(", where="gpu/vk/vk_framegen.cpp")
    display = block(source, "void display_main()", where="gpu/vk/vk_framegen.cpp")
    assert re.search(r"set->shown = -1;\s*set->by_time = false;", record), \
        "framegen_record: a reused set starts without times"
    m = re.search(r"if \(blend && set->made > 0 && fg\.game_ns > 0\) \{(.*?)\n    \}", record, re.S)
    assert m, "framegen_record: every fixed set with a frame before and a made frame gets its times"
    body = m.group(1)
    for part in ("fixed_dues(before, now, set->made, pace_lead(fg.game_ns, set->made) + extra, set->due);",
                 "set->span_ns = now - before;", "set->extra_ns = extra;", "set->by_time = true;",
                 "set->game[k] = k == set->made;"):
        assert part in body, "framegen_record's times: " + part
    assert "set->shown" not in body, "framegen_record: a fixed set keeps shown < 0; display_main decides on its times"
    assert "opts.pace" not in body, "framegen_record: the times do not depend on Frame pacing"
    assert record.index("if (auto_rate)") < record.index("fixed_dues("), "framegen_record: Auto keeps its own slots"
    assert record.index("note_maker(maker);") < record.index("fixed_dues("), \
        "framegen_record: the set's made frames are known before its times"

    assert 'getenv("RX_VK_FG_TIMELINE")' in display, "display_main: RX_VK_FG_TIMELINE=0 turns the times off"
    assert re.search(r"set->shown < 0 && fixed_on_timeline\(set->by_time, dev\.swap_mode == VK_PRESENT_MODE_FIFO_KHR, "
                     r"timeline_off\)", display), "display_main: the swapchain's mode decides, not Frame pacing"
    assert "s.timed = s.auto_timed || s.line;" in display, "display_main: such a set is shown at its times"
    assert re.search(r"int64_t due = timed \? j\.set->due\[k\]", display), "display_main: each frame at its own due time"
    assert "present_ahead_wanted(ahead_env, pace || s.line," in display, \
        "display_main: such a set is presented ahead with Frame pacing Off too"
    m = re.search(r"if \(s\.line\) \{(.*?)\n        \}\n", display, re.S)
    assert m, "display_main: the feedback of a set on the timeline"
    feed = m.group(1)
    assert re.search(r"if \(first\) \{.*pace_delay\(", feed, re.S) and \
        "const bool first = s.ahead && s.pending[0].used;" in display, \
        "display_main: only a set whose first copy was waited for feeds the GPU's delay back"
    assert "const int64_t at = s.ready_at ? s.ready_at : now_ns();" in feed, \
        "display_main: the copy's end as seen while the set before was shown, else now"
    assert "j.set->span_ns * 2 <= j.set->frame_ns * 3" in feed, \
        "display_main: a set after a long game frame does not feed it back"
    assert "j.set->extra_ns + (at - j.set->due[0]) + 1000000" in feed, \
        "display_main: the need is the set's own delay and its lateness, a millisecond to spare"
    loop = display[display.index("    for (;;) {"):]
    assert loop.index("vkWaitForFences") < loop.index("pace_delay("), \
        "display_main: the lateness is taken once the set's first copy is done"
    present_loop = loop.index("for (int k = 0; k < s.shown; k++) {")
    assert loop.index("pace_delay(") < present_loop, "display_main: the lateness is taken before the set's first present"
    assert present_loop < loop.index("take_early(s.shown - k, due);") < loop.index("wait_until_near("), \
        "display_main: the next set is taken while this one waits for its frames' times"
    assert re.search(r"for \(;;\) \{\s*take_early\(s\.shown - k, due\);.*?std::min<int64_t>\(due - now - 1000000, 2000000\)",
                     loop, re.S), \
        "display_main: the wait looks for the next set every 2 ms at most (at 2x it comes during the game frame's wait)"
    early = block(display, "const auto take_early = [&](int left, int64_t until)", where="gpu/vk/vk_framegen.cpp")
    assert "dev.swap_spare.load(std::memory_order_relaxed) < (uint32_t)(left + shown)" in early, \
        "take_early: only where the swapchain holds this set's images still to present and all of the next one's"
    assert "!on_line(j.set)" in early and "!taken[0].line || !taken[0].ahead" in early, \
        "take_early: only a set on the timeline after one presented ahead"
    assert "taken[1].ready_at = now_ns();" in loop, "display_main: a set taken early has its first copy's end seen"

    chain = block(main_cpp, "bool create_swapchain(", where="gpu/vk/vk_main.cpp")
    assert "const uint32_t fg_sets = mode == VK_PRESENT_MODE_FIFO_KHR ? 1 : 2;" in chain and \
        "caps.minImageCount + fg_sets * (uint32_t)swapchain_framegen()" in chain, \
        "create_swapchain: two sets' images where the swapchain does not wait for a refresh, one set's under FIFO"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source = (ROOT / "gpu" / "vk" / "vk_framegen.cpp").read_text(encoding="utf-8")
    main_cpp = (ROOT / "gpu" / "vk" / "vk_main.cpp").read_text(encoding="utf-8")
    check_sources(source, main_cpp)
    fixture = PREFIX + "\n".join(block(source, m, where="gpu/vk/vk_framegen.cpp") for m in (
        "void fixed_dues(", "int64_t pace_lead(", "int64_t pace_delay(", "bool fixed_on_timeline(")) + MAIN
    with tempfile.TemporaryDirectory(prefix="framegen-fixed-pace-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
