#include "stream_pressure.h"
#include <cassert>
#include <cstdio>
#include <vector>

using namespace mkwvk::stream_pressure;

struct Harness {
    Controller control;
    Sample sample;
    explicit Harness(Config config = {}, bool train = true) : control(config) {
        sample.now_ns = 1000000000;
        sample.host_available_bytes = 3ull << 30;
        sample.texture_bytes = 1ull << 30;
        sample.effective_texture_budget_bytes = 2560 * kMiB;
        sample.frame_ns = 10000000;
        sample.cpu_busy_ns = 5000000;
        sample.gpu_busy_ns = 5000000;
        sample.host_known = sample.timing_known = true;
        if (train)
            control.observe_upload(kMiB, 1000000, 500000);
    }
    void frame() {
        ++sample.frame;
        sample.now_ns += 16666667;
        sample.host_sample_ns = sample.now_ns;
        sample.timing_frame = sample.frame - 1;
        assert(control.begin_frame(sample));
    }
    void warm() {
        frame();
        frame();
        frame();
    }
};
static Request item(uint64_t resident = 8 * kMiB, uint64_t transient = 0) { return {resident, transient, 64 * 1024}; }
static void basic_and_bounds() {
    Harness h;
    assert(!h.control.reserve(item()));
    h.frame();
    assert(!h.control.reserve(item()));
    h.frame();
    assert(!h.control.reserve(item()));
    h.frame();
    assert(!h.control.reserve(item(9 * kMiB))); // An ineligible candidate does not block a smaller one.
    auto a = h.control.reserve(item(8 * kMiB, 8 * kMiB));
    auto b = h.control.reserve(item(8 * kMiB, 8 * kMiB));
    assert(a && b && a.id != b.id && h.control.tracked_bytes() == 32 * kMiB);
    assert(!h.control.reserve(item()));
    assert(!h.control.begin_frame(h.sample));
    assert(!h.control.reserve(item()));
    assert(h.control.finish(a, 7 * kMiB, 100000, 50000));
    assert(!h.control.finish(a, 7 * kMiB, 100000, 50000));
    assert(h.control.resident_bytes() == 7 * kMiB);
    assert(h.control.reserved_bytes() == 16 * kMiB);
    assert(h.control.cancel(b));
    assert(!h.control.cancel(b));
    assert(h.control.tracked_bytes() == 7 * kMiB);
    assert(!h.control.release_speculative(8 * kMiB));
    assert(h.control.release_speculative(7 * kMiB));
    assert(h.control.tracked_bytes() == 0);
}
static void memory_hysteresis() {
    Harness h;
    h.warm();
    h.sample.host_available_bytes = 1536 * kMiB;
    h.frame();
    assert(h.control.stop_reason() == Stop::memory);
    h.sample.host_available_bytes = 1600 * kMiB;
    h.frame();
    assert(h.control.stop_reason() == Stop::memory);
    h.sample.host_available_bytes = 1792 * kMiB;
    h.frame();
    assert(h.control.stop_reason() == Stop::recovering);
    h.frame();
    h.frame();
    assert(h.control.reserve(item()));

    Harness b;
    b.warm();
    b.sample.effective_texture_budget_bytes = b.sample.texture_bytes + 256 * kMiB;
    b.frame();
    assert(b.control.stop_reason() == Stop::memory);
    b.sample.effective_texture_budget_bytes += 32 * kMiB;
    b.frame();
    assert(b.control.stop_reason() == Stop::memory);
    b.sample.effective_texture_budget_bytes += 32 * kMiB;
    b.frame();
    assert(b.control.stop_reason() == Stop::recovering);
    b.frame();
    b.frame();
    assert(b.control.reserve(item()));

    Harness p;
    p.warm();
    p.sample.renderer_pressure = true;
    p.frame();
    assert(!p.control.reserve(item()));
    p.sample.renderer_pressure = false;
    p.warm();
    assert(p.control.reserve(item()));
    p.control.note_pressure();
    assert(!p.control.reserve(item()));
    p.frame();
    assert(p.control.stop_reason() == Stop::recovering);

    Harness stale;
    stale.warm();
    ++stale.sample.frame;
    stale.sample.timing_frame = stale.sample.frame - 1;
    stale.sample.now_ns += 1000000000;
    assert(stale.control.begin_frame(stale.sample));
    assert(stale.control.stop_reason() == Stop::memory);
    stale.sample.host_known = false;
    stale.warm();
    assert(!stale.control.reserve(item()));
}
static void timings_and_demand() {
    Harness h;
    h.warm();
    h.sample.frame_ns = 33333333;
    h.frame();
    assert(h.control.stop_reason() == Stop::slow_frame && !h.control.reserve(item()));
    h.sample.frame_ns = 10000000;
    h.sample.gpu_busy_ns = 18000000;
    h.frame();
    assert(!h.control.reserve(item()));
    h.sample.gpu_busy_ns = 5000000;
    h.sample.cpu_busy_ns = 16000000;
    h.frame();
    assert(!h.control.reserve(item()));
    h.sample.cpu_busy_ns = 5000000;
    h.sample.timing_known = false;
    h.frame();
    assert(!h.control.reserve(item()));
    h.sample.timing_known = true;
    h.warm();
    h.control.note_demand();
    assert(!h.control.reserve(item()));
    h.sample.demand_pending = true;
    h.warm();
    assert(!h.control.reserve(item()));
    h.sample.demand_pending = false;
    h.warm();
    assert(h.control.reserve(item()));
    ++h.sample.frame;
    h.sample.now_ns += 16666667;
    h.sample.host_sample_ns = h.sample.now_ns;
    h.sample.timing_frame = 0;
    assert(h.control.begin_frame(h.sample));
    assert(h.control.stop_reason() == Stop::slow_frame);

    Config no_seeds;
    no_seeds.seed_cpu_ns_per_mib = no_seeds.seed_gpu_ns_per_mib = 0;
    Harness untrained(no_seeds, false);
    untrained.warm();
    assert(!untrained.control.reserve(item()));
    assert(untrained.control.observe_upload(kMiB, 0, 500000));
    assert(!untrained.control.reserve(item()));
    assert(!untrained.control.observe_upload(0, 1000000, 500000));
    assert(untrained.control.observe_upload(kMiB, 1000000, 500000));
    assert(untrained.control.reserve(item()));
}
static void inflight_and_overruns() {
    Config config;
    config.max_requests_per_frame = 16;
    Harness h(config);
    h.warm();
    std::vector<Ticket> tickets;
    for (int i = 0; i < 8; ++i) {
        auto t = h.control.reserve({kMiB, kMiB, 1024});
        assert(t);
        tickets.push_back(t);
    }
    assert(!h.control.reserve({kMiB, kMiB, 1024}));
    h.frame();
    assert(h.control.reserved_bytes() == 16 * kMiB);
    assert(h.control.finish(tickets[0], kMiB, 10000, 5000));
    assert(h.control.reserved_bytes() == 14 * kMiB);
    assert(h.control.reserve({kMiB, kMiB, 1024}));

    Harness bad;
    bad.warm();
    auto t = bad.control.reserve(item());
    assert(t);
    assert(!bad.control.finish(t, 9 * kMiB, 100000, 50000));
    assert(bad.control.resident_bytes() == 0 && bad.control.reserved_bytes() == 8 * kMiB);
    bad.frame();
    assert(!bad.control.reserve(item()));
    assert(bad.control.cancel(t));
    bad.warm();
    assert(bad.control.reserve(item()));

    Harness slow;
    slow.warm();
    auto s = slow.control.reserve(item());
    assert(s);
    assert(slow.control.finish(s, 8 * kMiB, 2000000, 1000000));
    assert(slow.control.stop_reason() == Stop::time && !slow.control.reserve(item()));
    slow.warm(); // The learned expensive per-byte cost independently prevents another oversized transfer.
    assert(!slow.control.reserve(item()));
}
static void cap_and_turn() {
    Harness h;
    h.warm();
    for (int frame = 0; frame < 8; ++frame) {
        for (int n = 0; n < 2; ++n) {
            auto t = h.control.reserve(item());
            assert(t);
            assert(h.control.finish(t, 8 * kMiB, 100000, 50000));
        }
        h.sample.texture_bytes = (1ull << 30) + h.control.resident_bytes();
        h.frame();
    }
    assert(h.control.resident_bytes() == 128 * kMiB && !h.control.reserve(item()));
    assert(h.control.release_speculative(8 * kMiB));
    h.frame();
    assert(h.control.reserve(item()));

    Harness turn;
    turn.warm();
    uint64_t now = turn.sample.now_ns;
    Reclaim a;
    a.speculative = a.cpu_recoverable = a.renderer_safe_unused = true;
    a.last_gpu_use_value = 7;
    assert(!turn.control.may_reclaim(a, now, 6));
    assert(turn.control.may_reclaim(a, now, 7));
    a.gpu_written = true;
    assert(!turn.control.may_reclaim(a, now, 7));
    a.gpu_written = false;
    a.demanded = true;
    a.last_demand_ns = now;
    assert(!turn.control.may_reclaim(a, now + 1999999999, 7));
    assert(turn.control.may_reclaim(a, now + 2000000000, 7));
    turn.control.note_turn(now);
    assert(!turn.control.reserve(item()));
    a.demanded = false;
    assert(!turn.control.may_reclaim(a, now + 100000000, 7));
    turn.frame();
    assert(turn.control.stop_reason() == Stop::turn);
    turn.sample.now_ns = now + 2000000000;
    turn.warm();
    assert(turn.control.reserve(item()));
    a.renderer_safe_unused = false;
    assert(!turn.control.may_reclaim(a, turn.sample.now_ns, 7));
}
static void edge_reservations() {
    Harness host;
    host.warm();
    host.sample.host_available_bytes = 1537 * kMiB;
    host.frame();
    assert(!host.control.reserve(item(8 * kMiB, 8 * kMiB)) && host.control.stop_reason() == Stop::capacity);
    Harness budget;
    budget.warm();
    budget.sample.effective_texture_budget_bytes = budget.sample.texture_bytes + 257 * kMiB;
    budget.frame();
    assert(!budget.control.reserve(item()) && budget.control.stop_reason() == Stop::capacity);
    Harness attempts;
    attempts.warm();
    for (int i = 0; i < 16; i++)
        assert(!attempts.control.reserve(item(9 * kMiB)));
    assert(!attempts.control.reserve(item()));
    attempts.frame();
    assert(attempts.control.reserve(item()));
    Harness overflow;
    overflow.warm();
    assert(!overflow.control.reserve({1, kMax, 1024}));
    assert(overflow.control.reserve(item()));
    Harness clock;
    clock.warm();
    auto first = clock.control.reserve(item());
    assert(first);
    auto wrong = clock.sample;
    ++wrong.frame;
    --wrong.now_ns;
    assert(!clock.control.begin_frame(wrong));
    assert(clock.control.reserved_bytes() == 8 * kMiB);
    assert(!clock.control.finish({first.id + 100, 1, 1}, 1, 1, 1));
    first.resident_limit_bytes = kMax;
    assert(!clock.control.finish(first, 9 * kMiB, 1, 1)); // The controller uses its own slot's limit.
    Reclaim r;
    r.speculative = r.cpu_recoverable = r.renderer_safe_unused = true;
    r.in_flight = true;
    assert(!clock.control.may_reclaim(r, clock.sample.now_ns, 100));
    r.in_flight = false;
    r.cpu_recoverable = false;
    assert(!clock.control.may_reclaim(r, clock.sample.now_ns, 100));
    Harness costs(Config{}, false);
    costs.warm();
    assert(costs.control.observe_upload(kMiB, 1000, 0));
    assert(costs.control.observe_upload(kMiB, kMax, kMax));
    assert(!costs.control.reserve(item()));
}
static void paced_loading_and_imminent() {
    Harness h(Config{}, false);
    h.sample.frame_ns = 16700000;
    h.sample.paced = true;
    h.warm();
    auto seeded = h.control.reserve({64 * 1024, 64 * 1024, 64 * 1024});
    assert(seeded);
    assert(h.control.finish(seeded, 64 * 1024, 0, 0)); // Missing GPU timing keeps its conservative charge.
    h.sample.paced = false;
    h.frame();
    assert(!h.control.reserve(item()));
    h.sample.frame_ns = 0;
    h.warm();
    assert(h.control.reserve({64 * 1024, 0, 64 * 1024}));

    Harness load(Config{}, false);
    load.sample.loading = true;
    load.sample.paced = true;
    load.sample.frame_ns = 16700000;
    load.warm();
    auto large = load.control.reserve({kMiB, kMiB, 512 * 1024});
    assert(large);
    assert(load.control.finish(large, kMiB, 1500000, 0));
    assert(load.control.observe_upload(kMiB, 1000000, 0)); // CPU and GPU estimators train independently.
    auto tiny = load.control.reserve({64 * 1024, 0, 64 * 1024});
    assert(tiny);

    Harness recovery(Config{}, false);
    recovery.warm();
    Request near{2 * kMiB, 2 * kMiB, 256 * 1024, true};
    auto first = recovery.control.reserve(near);
    assert(first);
    assert(!recovery.control.reserve({64 * 1024, 0, 64 * 1024}));
    assert(recovery.control.finish(first, 2 * kMiB, 0, 0));
    for (int i = 1; i < 8; i++) {
        recovery.frame();
        assert(!recovery.control.reserve(near));
    }
    recovery.frame();
    auto next = recovery.control.reserve(near);
    assert(next);
    assert(recovery.control.cancel(next));
    recovery.sample.frame_ns = 40000000;
    recovery.frame();
    assert(!recovery.control.reserve(near));
}
static uint32_t rng = 9193;
static uint32_t next() {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}
static void randomized_ledger() {
    Harness h;
    h.warm();
    std::vector<Ticket> pending;
    uint64_t resident = 0, operations = 0;
    for (int frame = 0; frame < 20000; ++frame) {
        h.sample.host_available_bytes = (next() % 9 == 0) ? 1500 * kMiB : 3ull << 30;
        h.sample.renderer_pressure = next() % 17 == 0;
        h.sample.demand_pending = next() % 11 == 0;
        h.sample.frame_ns = next() % 13 == 0 ? 40000000 : 10000000;
        h.sample.texture_bytes = (1ull << 30) + resident;
        h.frame();
        for (int op = 0; op < 10; ++op) {
            ++operations;
            if (!pending.empty() && next() % 3 == 0) {
                auto t = pending.back();
                pending.pop_back();
                if (next() % 3 == 0)
                    assert(h.control.cancel(t));
                else {
                    assert(h.control.finish(t, t.resident_limit_bytes, 100000, 50000));
                    resident += t.resident_limit_bytes;
                }
            } else {
                Request r{(1 + next() % 8) * kMiB, (next() % 4) * kMiB, 64 * 1024};
                auto t = h.control.reserve(r);
                if (t)
                    pending.push_back(t);
            }
            if (resident && next() % 7 == 0) {
                uint64_t free = std::min(resident, uint64_t(1 + next() % 8) * kMiB);
                assert(h.control.release_speculative(free));
                resident -= free;
            }
            uint64_t outstanding = 0;
            for (auto t : pending)
                outstanding += t.resident_limit_bytes + t.transient_limit_bytes;
            assert(h.control.resident_bytes() == resident && h.control.reserved_bytes() == outstanding);
            assert(h.control.tracked_bytes() == resident + outstanding && h.control.tracked_bytes() <= 128 * kMiB);
        }
    }
    std::printf("%llu randomized reservation/completion/cancellation operations passed\n",
                (unsigned long long)operations);
}
int main() {
    static_assert(add(kMax, 1) == kMax && subtract(1, 2) == 0);
    basic_and_bounds();
    memory_hysteresis();
    timings_and_demand();
    inflight_and_overruns();
    cap_and_turn();
    edge_reservations();
    paced_loading_and_imminent();
    randomized_ledger();
    std::puts("PASS pressure hysteresis, seeded costs, paced loading, imminent recovery, demand priority, byte caps "
              "and ticket lifecycle");
}
