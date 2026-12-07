// (tests/test_present_shown.py) gpu/vk/present_shown.h: whether the presenter waits under FIFO for a present to be shown,
// and the shown time a present timing record gives. Made-up cases and a made-up clock
#include "../gpu/vk/present_shown.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <deque>

using namespace present_shown;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failed++; } } while (0)

struct Case {
    const char* name;
    In in;
    bool block, ask;
    Why why;
};

static In fifo(int cap, int refresh_mhz, bool timing = true, Switch sw = Switch::rule) {
    In in;
    in.cap = cap, in.refresh_mhz = refresh_mhz, in.timing_works = timing, in.sw = sw;
    return in;
}

// (A made-up FIFO swapchain: images, a display that shows the oldest queued present at each refresh and gives the image
// before back then, and a game whose own frame takes work(i) ns. The game asks for an image (blocking while none is free),
// presents, and with Hold in waits until the present Hold's back names is shown, as the presenter does before the next
// hand-over. use_hold false: never waited for, the rule without Hold)
struct Sim {
    int64_t refresh = 5555556;   // (180 Hz)
    int images = 4;
    struct Out {
        int frames = 0, switches = 0;
        double latency_p50 = 0, latency_p99 = 0, latency_max = 0;   // (present to shown, ms, after the first second)
        double wait_max = 0;           // (the longest the game waited in one frame for Hold's present, ms)
        double interval_mean = 0;      // (the game's frames, ms, after the first second)
        double held_share = 0;         // (frames with Hold in)
    };
    template <class Work>
    Out run(Work work, int64_t total_ns, bool use_hold, bool always = false) {
        Out o;
        Hold hold;
        std::deque<std::pair<int, int64_t>> queue;   // (queued presents: id, presented at)
        std::deque<int64_t> shown_at;                // (by id)
        int on_screen = -1;   // (the image shown: one image)
        int64_t next_vsync = refresh, t = 0;
        std::deque<double> lat;
        double interval_sum = 0;
        int interval_n = 0, held = 0;
        int64_t last_frame = 0;
        auto advance_display = [&](int64_t until) {   // (the refreshes up to until)
            while (next_vsync <= until) {
                if (!queue.empty()) {
                    const int id = queue.front().first;
                    shown_at[id] = next_vsync;
                    if (next_vsync > 1000000000) lat.push_back((next_vsync - queue.front().second) / 1e6);
                    queue.pop_front();
                    on_screen = id;
                }
                next_vsync += refresh;
            }
        };
        (void)on_screen;
        for (int i = 0; t < total_ns; i++) {
            const int64_t w = work(i, t);
            t += w;
            advance_display(t);
            // (the image's request: free while fewer than images are queued or on the screen)
            const int64_t asked = t;
            while ((int)queue.size() + 1 >= images) advance_display(t = next_vsync);
            const int64_t block = t - asked;
            queue.push_back({i, t});
            shown_at.push_back(-1);
            if (always) {   // (main: every present waited for until shown)
                const int64_t from = t;
                while (shown_at[i] < 0) advance_display(t = next_vsync);
                if (t > 1000000000) o.wait_max = std::fmax(o.wait_max, (t - from) / 1e6);
            } else if (use_hold) {
                if (hold.step(block, w, refresh, t)) o.switches++;
                if (hold.holding) {
                    held++;
                    const int target = i - hold.back;
                    const int64_t from = t;
                    while (target >= 0 && shown_at[target] < 0) advance_display(t = next_vsync);
                    if (t > 1000000000) o.wait_max = std::fmax(o.wait_max, (t - from) / 1e6);
                }
            }
            if (t > 1000000000) interval_sum += (t - last_frame) / 1e6, interval_n++;
            last_frame = t;
            o.frames++;
        }
        std::sort(lat.begin(), lat.end());
        if (!lat.empty()) {
            o.latency_p50 = lat[lat.size() / 2], o.latency_p99 = lat[lat.size() * 99 / 100], o.latency_max = lat.back();
        }
        o.interval_mean = interval_n ? interval_sum / interval_n : 0;
        o.held_share = o.frames ? (double)held / o.frames : 0;
        return o;
    }
};

int main() {
    std::deque<Case> cases;
    // (the rule, present timing working)
    cases.push_back({"uncapped @ 180 Hz", fifo(0, 180000), false, true, Why::uncapped});
    cases.push_back({"uncapped, refresh unknown", fifo(0, 0), false, true, Why::uncapped});
    cases.push_back({"cap 60 @ 60 Hz", fifo(60, 60000), true, false, Why::cap_at_refresh});
    cases.push_back({"cap 60 @ 59.94 Hz", fifo(60, 59940), true, false, Why::cap_at_refresh});
    cases.push_back({"cap 60 @ 62 Hz (within 5 %)", fifo(60, 62000), true, false, Why::cap_at_refresh});
    cases.push_back({"cap 60 @ 63 Hz (5 % over)", fifo(60, 63000), false, true, Why::cap_below_refresh});
    cases.push_back({"cap 60 @ 120 Hz", fifo(60, 120000), false, true, Why::cap_below_refresh});
    cases.push_back({"cap 60 @ 180 Hz", fifo(60, 180000), false, true, Why::cap_below_refresh});
    cases.push_back({"cap 144 @ 144 Hz", fifo(144, 144000), true, false, Why::cap_at_refresh});
    cases.push_back({"cap 60, refresh unknown", fifo(60, 0), true, false, Why::refresh_unknown});
    // (present timing not working there: waited for, as before)
    cases.push_back({"uncapped @ 180 Hz, no timing", fifo(0, 180000, false), true, false, Why::no_timing});
    cases.push_back({"cap 60 @ 120 Hz, no timing", fifo(60, 120000, false), true, false, Why::no_timing});
    cases.push_back({"cap 60 @ 60 Hz, no timing", fifo(60, 60000, false), true, false, Why::cap_at_refresh});
    // (frame generation and the output trial: waited for)
    {
        In in = fifo(0, 180000);
        in.framegen = true;
        cases.push_back({"uncapped @ 180 Hz, frame generation", in, true, false, Why::frame_generation});
        in = fifo(60, 120000);
        in.trial = true;
        cases.push_back({"cap 60 @ 120 Hz, trial frame", in, true, false, Why::trial});
    }
    // (the switch)
    cases.push_back({"=1, uncapped @ 180 Hz", fifo(0, 180000, true, Switch::always), true, false, Why::switch_wait});
    cases.push_back({"=1, cap 60 @ 120 Hz", fifo(60, 120000, true, Switch::always), true, false, Why::switch_wait});
    cases.push_back({"=0, uncapped @ 180 Hz, timing", fifo(0, 180000, true, Switch::rule_any), false, true, Why::uncapped});
    cases.push_back({"=0, uncapped, no timing", fifo(0, 180000, false, Switch::rule_any), false, false, Why::uncapped});
    cases.push_back({"=0, cap 60 @ 120 Hz, no timing", fifo(60, 120000, false, Switch::rule_any), false, false, Why::cap_below_refresh});
    cases.push_back({"=0, cap 60 @ 60 Hz", fifo(60, 60000, true, Switch::rule_any), true, false, Why::cap_at_refresh});
    {
        In in = fifo(0, 180000, false, Switch::rule_any);
        in.framegen = true;
        cases.push_back({"=0, frame generation", in, true, false, Why::frame_generation});
    }
    // (mailbox, immediate, no present wait: never waited for, nothing asked, as before)
    {
        In in = fifo(0, 180000);
        in.fifo = false;
        cases.push_back({"mailbox or immediate, uncapped", in, false, false, Why::not_fifo});
        in = fifo(60, 60000);
        in.fifo = false;
        cases.push_back({"mailbox or immediate, cap 60 @ 60 Hz", in, false, false, Why::not_fifo});
        in = fifo(60, 60000);
        in.present_wait = false;
        cases.push_back({"FIFO without present wait", in, false, false, Why::no_present_wait});
    }
    for (const Case& c : cases) {
        const Out o = decide(c.in);
        const bool ok = o.block == c.block && o.ask_timing == c.ask && o.why == c.why;
        std::printf("%s %-40s block %d ask %d (%s)\n", ok ? "ok  " : "FAIL", c.name, o.block, o.ask_timing, why_text(o.why));
        if (!ok) failed++;
        CHECK(!(o.block && o.ask_timing));   // (a present asks for its time only where it is not waited for)
    }
    CHECK(switch_of(nullptr) == Switch::rule && switch_of("") == Switch::rule && switch_of("2") == Switch::rule);
    CHECK(switch_of("1") == Switch::always && switch_of("0") == Switch::rule_any);
    CHECK(timing_on(nullptr) && timing_on("") && timing_on("1") && !timing_on("0"));

    // (the stage asked: first pixel out, else the later first pixel visible, else none)
    CHECK(stage_pick(1 | 2 | 4 | 8) == kFirstPixelOut);
    CHECK(stage_pick(1 | 8) == kFirstPixelVisible);
    CHECK(stage_pick(1 | 2) == 0 && stage_pick(0) == 0);

    // (a record into the shown time: a QPC of 10 MHz; the present returned at steady 5.000 s, the clocks read at steady
    // 5.030 s, host 7.030 s, QPC 100,300,000 (10.030 s); the screen at QPC 100,120,000 (10.012 s): 12 ms after the return,
    // on the host's clock 7.012 s)
    {
        Clocks c;
        c.hz = 10000000, c.domain_now = 100300000, c.steady_now_ns = 5030000000LL, c.host_now_ns = 7030000000LL;
        Shown s;
        CHECK(shown_of(100120000, 5000000000LL, c, s));
        CHECK(std::fabs(s.shown_ms - 12.0) < 1e-6);
        CHECK(s.shown_at_ns == 7012000000LL);
        CHECK(!shown_of(0, 5000000000LL, c, s));           // (no time)
        CHECK(!shown_of(100300001, 5000000000LL, c, s));   // (past the clocks' reading: not this domain)
        CHECK(shown_of(99990000, 5000000000LL, c, s) && s.shown_ms == 0.0);   // (before the return: 0, as the wait)
        // (nanoseconds, CLOCK_MONOTONIC's)
        c.hz = 1000000000, c.domain_now = 2000000000ULL, c.steady_now_ns = 900000000LL, c.host_now_ns = 900000000LL;
        CHECK(shown_of(1990000000ULL, 880000000LL, c, s) && std::fabs(s.shown_ms - 10.0) < 1e-6 && s.shown_at_ns == 890000000LL);
        // (a QPC near its top: no overflow)
        CHECK(ticks_ns(3 * 10000000LL + 5, 10000000) == 3000000500LL);
        CHECK(ticks_ns(9000000000000LL, 10000000) == 900000000000000LL);
    }

    // (Hold on a made-up FIFO swapchain at 180 Hz, 4 images)
    {
        Sim sim;
        const double R = sim.refresh / 1e6;
        auto fixed = [](int64_t ns) { return [ns](int, int64_t) { return ns; }; };
        // (below the refresh, 8.6 ms frames: never in; the game's own pace; one or two refreshes to the screen)
        Sim::Out a = sim.run(fixed(8600000), 10000000000LL, true);
        std::printf("below the refresh: switches %d, held %.0f%%, interval %.2f ms, latency p50 %.2f p99 %.2f ms\n",
                    a.switches, a.held_share * 100, a.interval_mean, a.latency_p50, a.latency_p99);
        CHECK(a.switches == 0 && a.held_share == 0);
        CHECK(std::fabs(a.interval_mean - 8.6) < 0.05);
        CHECK(a.latency_p99 <= 2 * R + 0.01);
        // (above the refresh, 3 ms frames: without Hold the queue fills, each frame behind the others)
        Sim::Out b0 = sim.run(fixed(3000000), 10000000000LL, false);
        Sim::Out b = sim.run(fixed(3000000), 10000000000LL, true);
        std::printf("above the refresh: latency p50 %.2f ms without Hold, %.2f ms with it (switches %d, the longest wait in a "
                    "frame %.2f ms)\n", b0.latency_p50, b.latency_p50, b.switches, b.wait_max);
        CHECK(b0.latency_p50 >= 2.5 * R);   // (the queue full: the case Hold is for)
        CHECK(b.switches == 1 && b.held_share > 0.95);   // (in at once, and stays)
        CHECK(b.latency_p50 <= R + 0.01);   // (one refresh at most, as the wait before)
        CHECK(std::fabs(b.interval_mean - R) < 0.05);   // (held at the refresh, as FIFO holds it)
        CHECK(b.wait_max <= 1.05 * R);   // (the queue drained a frame at a time: no frame waits for all of it)
        // (in, then the game slows below the refresh: out within two seconds, the game's own pace again)
        Sim::Out c = sim.run([](int, int64_t t) { return t < 4000000000LL ? 3000000LL : 8600000LL; }, 10000000000LL, true);
        std::printf("above, then below: switches %d, held %.0f%%\n", c.switches, c.held_share * 100);
        CHECK(c.switches == 2);
        CHECK(c.held_share < 0.75);
        // (around the refresh: frames 4.5 to 6.6 ms, a sine of 3 s, 30 s: no flip at every frame)
        auto sine = [](int, int64_t t) { return (int64_t)(5550000 + 1050000 * std::sin(t / 1e9 * 2 * 3.14159265 / 3)); };
        Sim::Out d = sim.run(sine, 30000000000LL, true);
        Sim::Out dm = sim.run(sine, 30000000000LL, false, true);
        std::printf("around the refresh: switches %d in 30 s, held %.0f%%, latency p99 %.2f ms, the longest wait in a frame "
                    "%.2f ms\n", d.switches, d.held_share * 100, d.latency_p99, d.wait_max);
        CHECK(d.switches <= 20);   // (a second at least in: one in and out per swing of the sine at most)
        CHECK(d.latency_p99 <= 3 * R + 0.01);
        std::printf("  main there: the longest wait in a frame %.2f ms, latency p99 %.2f ms\n", dm.wait_max, dm.latency_p99);
        // (going in, a frame waits for one queued present and the refresh under way, not for all the queue: up to 1.2
        // refreshes, where main, never with a queue, waits up to one)
        CHECK(d.wait_max <= 1.2 * R);
        // (in, then a 2 s pause (a load) and fast frames again: still in, no switch for the pause)
        {
            Hold h;
            int64_t t = 0;
            for (int i = 0; i < 20; i++) t += 3000000, h.step(4000000, 3000000, sim.refresh, t);
            CHECK(h.holding && h.switches == 1);
            t += 2000000000;
            h.step(0, 2000000000, sim.refresh, t);   // (the frame across the pause)
            for (int i = 0; i < 600; i++) t += 5600000, h.step(0, 3000000, sim.refresh, t);
            CHECK(h.holding && h.switches == 1);
        }
        // (one blocked request in a while: never in)
        Hold h;
        int in = 0;
        for (int i = 0; i < 100; i++) in += h.step(i % 5 == 0 ? 2000000 : 0, 8000000, sim.refresh, (int64_t)i * 8000000);
        CHECK(in == 0 && !h.holding);
        // (the refresh not known: never in)
        Hold u;
        for (int i = 0; i < 10; i++) u.step(3000000, 3000000, 0, (int64_t)i * 3000000);
        CHECK(!u.holding);
    }
    // (the rule with Hold in: waited for where the rule would not wait; a cap the refresh holds stays the cap's reason)
    {
        In in = fifo(0, 180000);
        in.fifo_holding = true;
        Out o = decide(in);
        CHECK(o.block && !o.ask_timing && o.why == Why::fifo_holding);
        in = fifo(60, 120000);
        in.fifo_holding = true;
        CHECK(decide(in).why == Why::fifo_holding);
        in = fifo(60, 60000);
        in.fifo_holding = true;
        CHECK(decide(in).why == Why::cap_at_refresh);
        in = fifo(0, 180000, false, Switch::rule_any);
        in.fifo_holding = true;
        CHECK(decide(in).block);   // (=0 without present timing too: Hold needs none)
    }

    // (a swapchain's own domain onto the host's counter: here ns against a 10 MHz QPC, pairs 1 s apart)
    {
        Calibration cal;
        uint64_t h = 0;
        CHECK(!cal.to_host(5000000000ULL, h));   // (no pair yet)
        CHECK(!cal.add(0, 99000000ULL, 0));   // (a local time of 0: nothing reached the stage yet, not taken)
        CHECK(!cal.add(3900000000ULL, 99000000ULL, 500000));   // (a deviation over 0.1 ms: not taken)
        CHECK(cal.add(4000000000ULL, 100000000ULL, 200));
        CHECK(!cal.to_host(5000000000ULL, h));   // (one pair: no rate)
        CHECK(!cal.add(3990000000ULL, 100500000ULL, 200));   // (a local clock gone back: not taken)
        CHECK(cal.add(5000000000ULL, 110000000ULL, 200));
        CHECK(cal.refused == 3);
        CHECK(cal.to_host(5012000000ULL, h) && h == 110120000ULL);   // (12 ms after the last pair)
        CHECK(cal.to_host(4990000000ULL, h) && h == 109900000ULL);   // (10 ms before it)
        // (then into the shown time as a QPC record: the same 12 ms as above)
        Clocks c;
        c.hz = 10000000, c.domain_now = 110300000, c.steady_now_ns = 5030000000LL, c.host_now_ns = 7030000000LL;
        Shown s;
        CHECK(cal.to_host(5012000000ULL, h) && shown_of(h, 5000000000LL, c, s) && std::fabs(s.shown_ms - 12.0) < 1e-6);
        Calibration still;   // (a local clock that did not move: no rate)
        still.add(7, 100, 0), still.add(7, 200, 0);
        CHECK(!still.to_host(7, h) && still.pairs == 1);
    }

    // (records to their asks: by id only, in any order; a late record still finds its ask; asks without a record aged out)
    {
        std::deque<Ask> q = {{1, 10}, {2, 20}, {3, 30}, {4, 40}, {5, 50}};
        Ask a{};
        CHECK(take(q, 1, a) && a.id == 1 && a.returned_ns == 10 && q.size() == 4);
        // (present 3's record before present 2's: each its own, 2 still waiting)
        CHECK(take(q, 3, a) && a.id == 3 && a.returned_ns == 30 && q.size() == 3 && q.front().id == 2);
        CHECK(!take(q, 0, a) && q.size() == 3);    // (a record without an id: no ask's)
        CHECK(!take(q, 99, a) && q.size() == 3);   // (an id no ask has: no ask's, nothing dropped)
        CHECK(take(q, 2, a) && a.returned_ns == 20 && q.size() == 2);   // (the late one, still present 2's)
        CHECK(!take(q, 2, a));                     // (taken once only)
        // (present 4's record never comes: aged out after its time, 5's kept)
        CHECK(age_out(q, 39 + 500, 500) == 0 && q.size() == 2);   // (499 ns old: kept)
        CHECK(age_out(q, 41 + 500, 500) == 1 && q.size() == 1 && q.front().id == 5);   // (501 ns old: gone; 5 kept)
        CHECK(take(q, 5, a) && a.returned_ns == 50 && q.empty());
    }
    // (the frame trace's shown times: in order, none written over, one a row)
    {
        ShownQueue sq;
        int64_t us = 0, at = 0;
        CHECK(!sq.take(us, at));   // (none: the row's -1)
        CHECK(sq.put(5000, 1) && sq.put(6000, 2));   // (one read gave two records)
        CHECK(sq.take(us, at) && us == 5000 && at == 1);
        CHECK(sq.take(us, at) && us == 6000 && at == 2);   // (the next row has the second, not lost)
        CHECK(!sq.take(us, at));
        int put = 0;
        for (int i = 0; i < 40; i++) put += sq.put(i, i);
        CHECK(put == (int)ShownQueue::kSize);   // (full: the newest dropped, the trace behind)
        CHECK(sq.take(us, at) && us == 0);
    }
    std::printf(failed ? "%d failed\n" : "all passed\n", failed);
    return failed ? 1 : 0;
}
