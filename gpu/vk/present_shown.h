// (longshot) Whether the presenter thread waits, under FIFO (V-Sync On), for each present to be shown (vk_replay.cpp
// presenter_loop), and the shown time a present timing record (VK_EXT_present_timing) gives without that wait.
//
// The wait holds the render thread's next hand-over until the frame before is on the screen: at most one frame waits for
// the screen, and the game is never further ahead than its own present had it. Below the refresh it cost frames and their
// evenness: with Skip Upscaler Wait the game's presents and the wait's release on the refresh grid beat against each other
// (2026-12-07, the walking route at 180 Hz: 90.7 against 95.7 fps, a third of the frames over 1.1 times the median against
// 7 %, on the screen 36 % of the frames 3 refreshes long against 9 %); with a late "shown" signal (Linux) it held the
// frame rate to the refresh over that delay. Where the game reaches the refresh it is what keeps FIFO's queue, and the
// latency, at one frame. So, RX_VK_PRESENT_SHOWN_WAIT unset (the rule):
//  - waited for, as before: at a cap the display's refresh holds (or with the refresh not known), with frame generation,
//    for an output-resolution trial's frame (its shown receipt), and while Hold sees FIFO holding the game (its queue full:
//    uncapped in a menu, on a 60 Hz screen);
//  - not waited for: uncapped, or at a cap the refresh does not hold (refresh >= cap * 1.05, as pace_cap_period), where
//    present timing works on the swapchain, so that the frame trace, the perf summary and the presenter's log keep their
//    shown times: each such present asks for its time on the screen, read back a present or two later. Where it does not
//    work (RX_VK_PRESENT_TIMING=0, no extension, a surface without its stages, no domain on the host's clock, no record
//    back for the swapchain's first asks) the present is waited for as before;
//  - RX_VK_PRESENT_SHOWN_WAIT=1: waited for as before, always; =0: the rule without the present timing condition (not waited
//    for where present timing does not work either: those presents have no shown time).
// Mailbox and immediate are never waited for, as before.
// Nothing of Vulkan and no clock here: tests/present_shown_test.cpp checks it on made-up cases.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

namespace present_shown {

/// RX_VK_PRESENT_SHOWN_WAIT: unset (or any other value) the rule; 1 always waited for under FIFO, as before; 0 the rule
/// without the present timing condition
enum class Switch { rule, always, rule_any };
inline Switch switch_of(const char* text) {
    if (text && !std::strcmp(text, "1")) return Switch::always;
    if (text && !std::strcmp(text, "0")) return Switch::rule_any;
    return Switch::rule;
}
/// RX_VK_PRESENT_TIMING: unset (or any other value) present timing where the driver has it; 0 none (the device and its
/// swapchains as before)
inline bool timing_on(const char* text) {
    return !(text && !std::strcmp(text, "0"));
}

enum class Why {
    not_fifo,           // (mailbox or immediate: never waited for)
    no_present_wait,    // (no VK_KHR_present_wait: never waited for, as before)
    switch_wait,        // (RX_VK_PRESENT_SHOWN_WAIT=1)
    frame_generation,
    trial,              // (an output-resolution trial's frame: its shown receipt)
    refresh_unknown,    // (a cap, the display's refresh not known)
    cap_at_refresh,     // (a cap the display's refresh holds)
    no_timing,          // (uncapped or below the refresh, but no present timing on this swapchain)
    uncapped,
    cap_below_refresh,
    fifo_holding,       // (uncapped or below the refresh, but FIFO's queue is full: the game reaches the refresh, Hold)
};

struct In {
    bool fifo = true;           // (the swapchain's present mode is FIFO)
    bool present_wait = true;   // (VK_KHR_present_wait on the device)
    int cap = 0;                // (the frame rate cap, frame_rate_cap_now: 0 or less uncapped)
    int refresh_mhz = 0;        // (the display's refresh, mHz: 0 not known)
    bool framegen = false;      // (frame generation on)
    bool trial = false;         // (the frame carries an output-resolution trial)
    bool timing_works = false;  // (present timing works on this swapchain, so far)
    bool fifo_holding = false;  // (Hold: FIFO holds the game, its queue full)
    Switch sw = Switch::rule;
};

struct Out {
    bool block;        // (the presenter waits for the present to be shown)
    bool ask_timing;   // (the present asks for its time on the screen)
    Why why;
};

inline Out decide(const In& in) {
    if (!in.fifo) return {false, false, Why::not_fifo};
    if (!in.present_wait) return {false, false, Why::no_present_wait};
    if (in.sw == Switch::always) return {true, false, Why::switch_wait};
    if (in.framegen) return {true, false, Why::frame_generation};
    if (in.trial) return {true, false, Why::trial};
    const bool capped = in.cap > 0;
    if (capped && in.refresh_mhz <= 0) return {true, false, Why::refresh_unknown};
    // (the same line as pace_cap_period's: a display that does not hold the cap runs at least 5 % faster than it)
    if (capped && (int64_t)in.refresh_mhz < (int64_t)in.cap * 1050) return {true, false, Why::cap_at_refresh};
    // (no cap, or one below the refresh, says nothing of the frame rate the game reaches: where it reaches the refresh,
    // FIFO's queue fills and each frame waits for the screen behind the ones queued. Hold sees it)
    if (in.fifo_holding) return {true, false, Why::fifo_holding};
    const Why free = capped ? Why::cap_below_refresh : Why::uncapped;
    if (in.timing_works) return {false, true, free};
    if (in.sw == Switch::rule_any) return {false, false, free};
    return {true, false, Why::no_timing};
}

inline const char* why_text(Why w) {
    switch (w) {
    case Why::not_fifo: return "not FIFO";
    case Why::no_present_wait: return "no VK_KHR_present_wait";
    case Why::switch_wait: return "RX_VK_PRESENT_SHOWN_WAIT=1";
    case Why::frame_generation: return "frame generation";
    case Why::trial: return "an output-resolution trial's frame";
    case Why::refresh_unknown: return "a frame rate cap, the display's refresh not known";
    case Why::cap_at_refresh: return "a frame rate cap the display's refresh holds";
    case Why::no_timing: return "uncapped or a cap below the refresh, but no present timing on this swapchain";
    case Why::uncapped: return "uncapped";
    case Why::cap_below_refresh: return "a frame rate cap below the display's refresh";
    case Why::fifo_holding: return "FIFO holds the game at the refresh: its queue full";
    }
    return "?";
}

/// Whether FIFO holds the game (its queue full), from what the render thread waits for each frame, so that the presents
/// the rule does not wait for are waited for again while it does. Not waiting, FIFO's queue fills where the game reaches
/// the refresh (uncapped in a menu, a light scene, a 60 Hz screen): each frame then waits behind the queued ones, a
/// refresh each (2026-12-07, 180 Hz: 21 ms more at the start-up's 180 fps). The game is held at the image's request
/// (vkAcquireNextImageKHR and the image's free wait): no image is free while all of them wait for the screen.
///  - in: the request blocked (kBlockNs or more) on kInOf of the last kOf frames;
///  - out: the game's own frame (the time between two hand-overs less the waits for the presenter and the image) longer
///    than a refresh (kSlow) on kOutShare of a second's frames, kOutFrames of them at least, after kHoldNs at least in: the
///    game cannot fill the queue. A gap of kGapNs or more between two frames (a load, a swapchain made again) starts the
///    counting again: the frame across it is no frame of the game's.
/// In and out apart, and a second at least in, so that a game at the refresh does not go in and out each frame. Going in,
/// the queue holds the frames before: the presenter waits first for a present kDrainFrom back (its own wait's present
/// would hold the game for all of them at once), then one nearer each frame, back the count to wait behind
struct Hold {
    static constexpr int64_t kBlockNs = 500000;   // (0.5 ms: an image free at once comes back in microseconds)
    static constexpr int kOf = 5, kInOf = 3;
    static constexpr int64_t kHoldNs = 1000000000;
    static constexpr double kSlow = 1.05, kOutShare = 0.8;
    static constexpr int kOutFrames = 10;
    static constexpr int64_t kGapNs = 250000000;
    static constexpr int kDrainFrom = 2;
    bool holding = false;
    int back = 0;              // (the presenter waits for the present this many back: 0 its own)
    unsigned recent = 0;       // (the last kOf frames, a bit each: blocked)
    int64_t since = 0;         // (when it went in)
    int64_t window_at = 0;     // (the second the frames are counted in)
    int64_t last_at = 0;       // (the step before: 0 none)
    int frames = 0, slow = 0;
    int switches = 0;
    /// One frame at the hand-over: block_ns its image's request, work_ns the game's own frame (negative: not known),
    /// refresh_ns the display's (0 not known: never in), now_ns any clock. True when it changed
    bool step(int64_t block_ns, int64_t work_ns, int64_t refresh_ns, int64_t now_ns) {
        const bool gap = last_at && now_ns - last_at >= kGapNs;
        last_at = now_ns;
        if (back > 0) back--;
        if (gap) {   // (counted again from here, in or out)
            recent = 0, window_at = now_ns, frames = slow = 0;
            return false;
        }
        if (!holding) {
            recent = ((recent << 1) | (block_ns >= kBlockNs ? 1u : 0u)) & ((1u << kOf) - 1);
            int n = 0;
            for (unsigned b = recent; b; b &= b - 1) n++;
            if (refresh_ns <= 0 || n < kInOf) return false;
            holding = true, back = kDrainFrom, since = now_ns, window_at = now_ns, frames = slow = 0, switches++;
            return true;
        }
        if (work_ns >= 0) frames++, slow += work_ns > (int64_t)(refresh_ns * kSlow);
        if (now_ns - window_at < 1000000000) return false;
        const bool out = now_ns - since >= kHoldNs && frames >= kOutFrames && slow >= kOutShare * frames;
        window_at = now_ns, frames = slow = 0;
        if (!out) return false;
        holding = false, back = 0, recent = 0, switches++;
        return true;
    }
};

/// The stage a present asks for, of those its surface reports (VkPresentStageFlagBitsEXT's values: 4 first pixel out, 8
/// first pixel visible): first pixel out, else first pixel visible (the closest later one); 0 none (the earlier stages
/// are not the screen's: present timing does not count as working)
constexpr uint32_t kFirstPixelOut = 4, kFirstPixelVisible = 8;
inline uint32_t stage_pick(uint32_t stages) {
    return stages & kFirstPixelOut ? kFirstPixelOut : stages & kFirstPixelVisible ? kFirstPixelVisible : 0;
}

/// ticks of a counter at hz, in ns, without overflow for any span a present has
inline int64_t ticks_ns(int64_t ticks, int64_t hz) {
    return ticks / hz * 1000000000LL + ticks % hz * 1000000000LL / hz;
}

/// The clocks read together at a read-back: the record domain's counter, the steady clock (the present's return time's) and
/// the host's clock (shown_at_ns's), ns; hz the domain's ticks a second (QueryPerformanceFrequency, 1e9 for CLOCK_MONOTONIC)
struct Clocks {
    uint64_t domain_now = 0;
    int64_t hz = 0;
    int64_t steady_now_ns = 0;
    int64_t host_now_ns = 0;
};
struct Shown {
    double shown_ms = 0;       // (from the present's return to the screen, as the wait measured it)
    int64_t shown_at_ns = 0;   // (on the host's clock)
};
/// A record's screen time (at, in the domain's ticks) for the present that returned at returned_ns (steady clock): false
/// for no time, or one past the clocks' reading (a domain that is not the one read)
inline bool shown_of(uint64_t at, int64_t returned_ns, const Clocks& c, Shown& out) {
    if (!at || c.hz <= 0 || at > c.domain_now) return false;
    const int64_t ago = ticks_ns((int64_t)(c.domain_now - at), c.hz);
    const int64_t steady_at = c.steady_now_ns - ago;
    // (the screen can be reached before the call came back where the present blocks until the refresh: 0 then, as the wait)
    out.shown_ms = steady_at > returned_ns ? (steady_at - returned_ns) / 1e6 : 0.0;
    out.shown_at_ns = c.host_now_ns - ago;
    return true;
}

/// A domain of the swapchain's own (VK_TIME_DOMAIN_SWAPCHAIN_LOCAL_EXT or PRESENT_STAGE_LOCAL_EXT, the only ones some
/// drivers give: NVIDIA's on Windows) against the host's counter: pairs read together by vkGetCalibratedTimestampsKHR, a
/// second or more apart. Its rate is measured from the first pair and the last, not assumed; to_host gives nothing before
/// two pairs. A pair is not taken with a local time of 0 (nothing reached that stage yet) or one that did not move forward,
/// nor with a deviation over kMaxDeviationNs: one bad first pair would put every time of the swapchain off
struct Calibration {
    static constexpr uint64_t kMaxDeviationNs = 100000;   // (0.1 ms)
    uint64_t first_local = 0, last_local = 0;
    uint64_t first_host = 0, last_host = 0;   // (the host's counter, the domain the record is read in: Clocks.hz ticks)
    int pairs = 0, refused = 0;
    /// true when taken
    bool add(uint64_t local, uint64_t host, uint64_t deviation_ns) {
        if (!local || !host || deviation_ns > kMaxDeviationNs || (pairs && (local <= last_local || host <= last_host))) {
            refused++;
            return false;
        }
        if (!pairs) first_local = local, first_host = host;
        last_local = local, last_host = host, pairs++;
        return true;
    }
    /// a local time on the host's counter: false before two pairs, or with a local clock that did not move forward
    bool to_host(uint64_t local, uint64_t& host) const {
        if (pairs < 2 || last_local <= first_local || last_host <= first_host || !local) return false;
        const long double rate = (long double)(last_host - first_host) / (long double)(last_local - first_local);
        const long double at = (long double)last_host + ((long double)local - (long double)last_local) * rate;
        if (at <= 0) return false;
        host = (uint64_t)at;
        return true;
    }
};

/// A present that asked for its time, waiting for its record: its present id (VkPresentId2KHR's) and its return time
struct Ask {
    uint64_t id;
    int64_t returned_ns;
};
/// The ask a record answers: the one with its present id only, never one by its place, so a present whose record never
/// comes cannot shift the others onto the wrong presents. The records are read out of order
/// (VK_PAST_PRESENTATION_TIMING_ALLOW_OUT_OF_ORDER_RESULTS_BIT_EXT): one late or lost record does not hold the ones behind
/// it, and only the ask taken goes; an ask whose record never comes is aged out (age_out). A record without an id, or with
/// one no ask has, is no ask's: false, the asks unchanged. Q: a deque
template <class Q>
bool take(Q& asks, uint64_t record_id, Ask& out) {
    if (!record_id) return false;
    for (size_t i = 0; i < asks.size(); i++)
        if (asks[i].id == record_id) {
            out = asks[i];
            asks.erase(asks.begin() + (long)i);
            return true;
        }
    return false;
}
/// The asks that returned more than max_age_ns before now_ns: their records are not coming (a present the screen never
/// showed, a window covered); dropped, oldest first. Their count
template <class Q>
int age_out(Q& asks, int64_t now_ns, int64_t max_age_ns) {
    int n = 0;
    while (!asks.empty() && now_ns - asks.front().returned_ns > max_age_ns) asks.pop_front(), n++;
    return n;
}

/// The shown times on their way from the presenter thread to the frame trace's rows, in order: one producer (the presenter),
/// one consumer (the trace's row). A row takes one; a read that gave two puts both in, so none is written over and the next
/// row has the second. Full: the newest is dropped (the trace is behind)
struct ShownQueue {
    static constexpr uint32_t kSize = 16;
    int64_t us[kSize] = {}, at[kSize] = {};
    std::atomic<uint32_t> head{0}, tail{0};   // (head: the next to write, the presenter's; tail: the next to read)
    bool put(int64_t shown_us, int64_t shown_at) {
        const uint32_t h = head.load(std::memory_order_relaxed);
        if (h - tail.load(std::memory_order_acquire) >= kSize) return false;
        us[h % kSize] = shown_us, at[h % kSize] = shown_at;
        head.store(h + 1, std::memory_order_release);
        return true;
    }
    /// the oldest not taken: false when none (the row's -1)
    bool take(int64_t& shown_us, int64_t& shown_at) {
        const uint32_t t = tail.load(std::memory_order_relaxed);
        if (t == head.load(std::memory_order_acquire)) return false;
        shown_us = us[t % kSize], shown_at = at[t % kSize];
        tail.store(t + 1, std::memory_order_release);
        return true;
    }
};

}  // namespace present_shown
