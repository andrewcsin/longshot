// (longshot) HOS_RESERVE_LEND=1 (an experiment, off unless set): when the render thread lends the host's reserved core to the
// game's threads, and when it takes it back. The render thread decides, from its own times over windows of presents
// (vk_replay.cpp lend_present); the host moves the game's threads (MkwVkHost reserved_lend, host/hos_thread.c). Kept apart so
// the rule is checked without the renderer (tests/test_reserved_lend.py).
//
// From 8 logical processors the host keeps one whole core from the game's threads for the render thread. On a CPU with few
// cores that is a large share of the game's: Lost Woods held to 4 cores of 2 (a 5700X3D's 0xff, 2026-11-23, 3 pairs) made
// 64.59 fps with the core kept and 70.14 with HOS_RESERVE_CORE=0, while the render thread was idle 57-59 % of each frame
// (its jobs 6.3-6.7 of 15.5 ms); on 6 cores of 2, 75.99 against 78.99, idle about 55 %. Where the render thread holds the
// frame the core pays: Hyrule Field on 4 cores, 78.04 kept against 75.64 without, idle about 16 %. So the core is lent while
// the render thread's idle share stays high and taken back when it falls:
//   - idle: a window's time less the render thread's jobs and less the game's pacing (the host's frame-pacing sleeps): a
//     thread that waits because the frame is paced is not idle in this sense;
//   - lend: two windows of kLendPresents in a row each above kLendIdle (40 %); take back: one window of kBackPresents
//     below kBackIdle (30 %). Taking back is the urgent side: a scene that turns render-bound must not wait 8 s. Lent, the
//     render thread's jobs grow (6.3-6.7 -> 7.0-7.2 ms in Lost Woods on 4 cores) and its idle share falls to about 50 %:
//     inside the lent band;
//   - a window the game's limiter held at all (its pacing sleeps over kLendPacedShare of it, 0.5 %) never lends: at a frame
//     cap where the game already paces, the switch changes nothing (Lost Woods on 4 cores at the 60 cap paces 5-6 % kept;
//     uncapped, every window that lent had 0.00 ms of pacing a frame). Lent, the core is taken back when the idle share falls
//     under kBackIdle; the pacing is not idle (it is subtracted, above), so a heavily paced window can take it back too. In
//     the game that is how the title screen's lend is returned: the title is unpaced and lends, and the save's load is paced
//     (2.5-3.7 ms a frame of 4.2: idle 18-28 %), before play;
//   - a window with a present over kLongestNs, or under kMinPresentsPerSecond (a load, a pause, a menu), decides nothing
//     for a lend (the count of high windows starts again) and takes a lent core back (a guard; in the runs measured the idle
//     rule had taken it back first);
//   - no lend within kQuietNs (20 s of the windows' time) after a take-back. That bounds the changes by construction: any
//     20 s holds at most two (a lend, then a take-back, then nothing until 20 s later), whatever the scene does. Without it a
//     scene whose idle the lend moves across both marks cycles (sol r3: at the 60 cap with 9.5 / 10 ms of render jobs and
//     0.4 / 11 % pacing, 10 changes in 60 s; uncapped with 9 ms of jobs at 16 / 12 ms frames, 11; a 300 ms hitch every 10 s,
//     3.7 per 20 s), and thresholds only move the cycle (rounds 1-3). The high windows still count meanwhile: the shortest
//     take-back-to-lend gap measured in any run was about 21.7 s (the save's load to Lost Woods), so no measured run changes.
#pragma once

#include <cstdint>

namespace mkwvk::rt_lend {

constexpr int kLendPresents = 300;   // (a window while the core is kept: two of them, about 8 s at 75 fps, before a lend)
constexpr int kBackPresents = 120;   // (a window while it is lent: about 1.6 s at 75 fps before a take-back)
constexpr int kLendWindows = 2;
constexpr double kLendIdle = 0.40;   // (Lost Woods 57-59 % kept, about 50 % lent; Hyrule about 16 %)
constexpr double kBackIdle = 0.30;
constexpr double kLendPacedShare = 0.005;   // (the game's limiter held frames at all: no lend (60 cap, kept: 5-6 %))
constexpr int64_t kLongestNs = 250000000;   // (a present over 250 ms in the window: a load or a hitch)
constexpr double kMinPresentsPerSecond = 20;   // (fewer: a menu, a pause, a load)
constexpr int64_t kQuietNs = 20000000000;   // (no lend this long after a take-back: at most two changes in any 20 s)

/// One window of presents, as the render thread counts it
struct Window {
    int presents = 0;
    int64_t span_ns = 0;      // (from the window's first present to its last)
    int64_t job_ns = 0;       // (the render thread's jobs in it)
    int64_t paced_ns = 0;     // (the game's frame-pacing sleeps in it, the host's count)
    int64_t longest_ns = 0;   // (the longest present-to-present time in it)
};

struct State {
    bool lent = false;
    int high = 0;   // (windows in a row above kLendIdle, while kept)
    int64_t since_back_ns = -1;   // (the windows' time since the last take-back; -1 before the first)
};

enum Verdict { kNone, kLend, kTakeBack };

/// How many presents the next window has
constexpr int window_presents(const State& s) { return s.lent ? kBackPresents : kLendPresents; }

/// The render thread's idle share of a window, its pacing not counted as idle (0 for an empty window)
constexpr double idle_share(const Window& w) {
    if (w.span_ns <= 0) return 0;
    const int64_t idle = w.span_ns - w.job_ns - w.paced_ns;
    return idle > 0 ? (double)idle / (double)w.span_ns : 0;
}

/// Whether a window decides anything: none over kLongestNs, at least kMinPresentsPerSecond
constexpr bool decides(const Window& w) {
    return w.presents > 0 && w.span_ns > 0 && w.longest_ns <= kLongestNs &&
           (double)w.presents * 1e9 >= kMinPresentsPerSecond * (double)w.span_ns;
}

/// A window's verdict, and s updated to it
constexpr Verdict decide(State& s, const Window& w) {
    if (s.since_back_ns >= 0 && w.span_ns > 0) s.since_back_ns += w.span_ns;
    if (!decides(w)) {   // (a load, a pause, a menu: no lend; a lent core taken back)
        s.high = 0;
        if (!s.lent) return kNone;
        s.lent = false;
        s.since_back_ns = 0;
        return kTakeBack;
    }
    const double idle = idle_share(w);
    if (s.lent) {
        if (idle >= kBackIdle) return kNone;
        s.lent = false;
        s.since_back_ns = 0;
        return kTakeBack;
    }
    if (idle <= kLendIdle || (double)w.paced_ns > kLendPacedShare * (double)w.span_ns) {
        s.high = 0;
        return kNone;
    }
    if (++s.high < kLendWindows) return kNone;
    if (s.since_back_ns >= 0 && s.since_back_ns < kQuietNs) return kNone;   // (too soon after a take-back; the count goes on)
    s.high = 0;
    s.lent = true;
    return kLend;
}

}   // namespace mkwvk::rt_lend
