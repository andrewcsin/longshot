// gpu/vk/precompile_handoff.h run with workers whose create blocks, as vk_draw.cpp precompile_run's workers use it under
// dev.fixes.compiler_service (MoltenVK): the shape of the Mac's start 12 (every worker held by a compile of minutes while most of
// the work is still to hand out), the rule as it was for every other driver, the share of workers behind the game, the
// stragglers named, every item built once; the slow-compile watch, the slow list and the order. tests/test_precompile_handoff.py.
#include "precompile_handoff.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace precompile_handoff;

static int fails = 0;
#define CHECK(c, ...)                                                                                                                \
    do {                                                                                                                             \
        if (!(c)) {                                                                                                                  \
            std::printf("FAIL: " __VA_ARGS__);                                                                                       \
            std::printf("\n");                                                                                                       \
            fails++;                                                                                                                 \
        }                                                                                                                            \
    } while (0)

static int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static double now_s() { return (double)now_ns() / 1e9; }

/// A pipeline create that blocks: a giant item's waits until the test opens the gate (Metal's compiler service on a compile of
/// minutes); any other takes a millisecond
struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    bool open = false;
    void wait() {
        std::unique_lock lk(mu);
        cv.wait(lk, [&] { return open; });
    }
    void release() {
        {
            std::lock_guard lk(mu);
            open = true;
        }
        cv.notify_all();
    }
};

struct Run {
    Run(size_t total, unsigned workers, std::set<size_t> giants)
        : total(total), workers(workers), giants(std::move(giants)), slots(workers), behind(workers), built(total) {
        for (auto& b : built) b = 0;
    }
    size_t total;
    unsigned workers;
    std::set<size_t> giants;
    Gate gate;
    std::atomic<size_t> next{0}, done{0};
    Slots slots;
    Behind behind;
    std::vector<std::atomic<int>> built;
    std::atomic<unsigned> took_behind{0};   // (workers that took an item once the game had started)
    std::atomic<bool> last_out{false};
    std::mutex mu;
    std::vector<std::pair<size_t, double>> stragglers;   // (item, seconds: named as each finished)

    // (vk_draw.cpp precompile_run's worker under compiler_service: the share behind the game asked before each claim, the item in
    // a slot while it is built, a straggler named when it ends, the last one out behind the game said)
    void worker() {
        const size_t slot = slots.take();
        bool counted = false;
        for (;;) {
            if (!behind.go_on()) return;
            const size_t i = next.fetch_add(1);
            if (i >= total) {
                if (behind.leave() && behind.on()) last_out = true;
                return;
            }
            if (behind.on() && !counted) counted = true, took_behind++;
            slots.begin(slot, i, now_ns());
            if (giants.count(i)) gate.wait();
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
            built[i]++;
            bool straggler = false;
            const double s = (double)slots.end(slot, now_ns(), &straggler) / 1e9;
            if (straggler) {
                std::lock_guard lk(mu);
                stragglers.emplace_back(i, s);
            }
            done++;
        }
    }
};

struct Outcome {
    bool handed = false;
    double waited = 0;
    size_t done_at = 0, next_at = 0, marked = 0;
};

/// The wait as precompile_run makes it; release_after: the gate opened by another thread after that long (0: at the hand-off)
static Outcome go(Run& r, Rule rule, int stall_s, double slow_s, double release_after, unsigned share) {
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < r.workers; w++) pool.emplace_back([&r] { r.worker(); });
    std::thread opener;
    if (release_after > 0)
        opener = std::thread([&r, release_after] {
            std::this_thread::sleep_for(std::chrono::duration<double>(release_after));
            r.gate.release();
        });
    Outcome o;
    const double t0 = now_s();
    o.handed = wait(
        r.done, r.next, r.total, pool.size(), stall_s, slow_s, rule, [] {}, [] { return false; },
        [] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }, now_s, [&] { return r.slots.youngest_s(now_ns()); },
        [&](double) {
            o.done_at = r.done.load(), o.next_at = r.next.load();
            r.behind.start(share);
            o.marked = r.slots.mark_stragglers(now_ns(), [](size_t, double) {});
            if (r.behind.alive() == 0) r.last_out = true;
        });
    o.waited = now_s() - t0;
    if (o.handed && release_after <= 0) r.gate.release();
    for (auto& t : pool) t.join();
    if (opener.joinable()) opener.join();
    return o;
}

static void check_all_built(Run& r, const char* what) {
    size_t once = 0;
    for (auto& b : r.built) once += b.load() == 1;
    CHECK(once == r.total, "%s: %zu of %zu items built exactly once", what, once, r.total);
    CHECK(r.done.load() == r.total, "%s: done %zu of %zu", what, r.done.load(), r.total);
}

/// (6) The giant compiles (Giants): vk_draw.cpp behind_worker's loop, before the game and behind it, with the real claim_below and
/// Giants. A giant item (more words than the gate's) waits on the gate until the test opens it and then runs 20 ms (50 ms when it
/// starts behind the game); every other item takes a millisecond, but `stuck`, which waits for unstick. in_flight counts the
/// giants being built as the fake create sees them, whatever the gate counts; behind_in_flight those begun behind the game
struct GiantRun {
    GiantRun(size_t total, unsigned workers, std::set<size_t> giants, unsigned cap)
        : total(total), workers(workers), giants(std::move(giants)), gate(cap, 100000, workers), slots(workers), behind(workers),
          built(total) {
        for (auto& b : built) b = 0;
    }
    size_t total;
    unsigned workers;
    std::set<size_t> giants;
    Giants gate;
    Gate open;
    Slots slots;
    Behind behind;
    std::atomic<size_t> next{0}, done{0}, small_while_deferred{0};
    std::vector<std::atomic<int>> built;
    std::atomic<int> in_flight{0}, peak{0}, behind_in_flight{0}, behind_peak{0};
    std::atomic<unsigned> took_behind{0};
    std::atomic<bool> last_out{false}, handed{false};
    size_t stuck = ~size_t(0);
    Gate unstick;
    std::atomic<size_t> small_beside_giants{0};   // (small items built behind the game while a giant begun there was in flight)
    std::mutex mu;
    std::vector<std::pair<size_t, size_t>> deferrals;   // (item, the count its line says)
    const std::vector<uint32_t> runs;                   // (one item at a time, as the compute programs are taken)

    void worker() {
        const size_t slot = slots.take();
        size_t i = 0, run_end = 0;
        bool held = false, counted = false;
        for (;;) {
            if (++i >= run_end) {
                if (held) gate.end(), held = false;
                if (!behind.go_on()) return;
                size_t n = 1;
                const Giants::Got got = gate.next([&](size_t* take) { return claim_below(next, runs, total, take); }, total,
                                                  [&](size_t at) -> uint64_t { return giants.count(at) ? 150000 : 1000; },
                                                  [&](size_t at, size_t count) {
                                                      std::lock_guard lk(mu);
                                                      deferrals.emplace_back(at, count);
                                                  },
                                                  &i, &n, &held);
                if (got == Giants::Got::Wait) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    i = run_end = 0;
                    continue;
                }
                if (got == Giants::Got::None) {
                    next++;   // (out: the wait counts the workers that ran out)
                    if (behind.leave() && behind.on()) last_out = true;
                    return;
                }
                CHECK(held == (giants.count(i) != 0), "giants: item %zu given %s a place among the giants", i, held ? "with" : "without");
                run_end = i + n;
            }
            if (behind.on() && !counted) counted = true, took_behind++;
            slots.begin(slot, i, now_ns());
            if (giants.count(i)) {
                const bool after = handed.load();
                const int f = ++in_flight;
                for (int p = peak.load(); f > p && !peak.compare_exchange_weak(p, f);) {
                }
                if (after) {
                    const int b = ++behind_in_flight;
                    for (int p = behind_peak.load(); b > p && !behind_peak.compare_exchange_weak(p, b);) {
                    }
                }
                open.wait();
                std::this_thread::sleep_for(std::chrono::milliseconds(after ? 50 : 20));
                if (after) behind_in_flight--;
                in_flight--;
            } else {
                if (i == stuck) unstick.wait();
                if (gate.waiting()) small_while_deferred++;
                if (handed.load() && behind_in_flight.load() > 0) small_beside_giants++;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            built[i]++;
            slots.end(slot, now_ns(), nullptr);
            done++;
        }
    }
    void check(const char* what, unsigned cap) {
        size_t once = 0;
        for (auto& b : built) once += b.load() == 1;
        CHECK(once == total, "%s: %zu of %zu items built exactly once", what, once, total);
        CHECK(done.load() == total, "%s: done %zu of %zu", what, done.load(), total);
        CHECK(peak.load() <= (int)cap && gate.peak() <= cap, "%s: %d giants in flight at once (the gate counted %u), the bound is %u",
              what, peak.load(), gate.peak(), cap);
        CHECK(gate.waiting() == 0 && gate.running() == 0, "%s: %zu giants still deferred, %u in flight at the end", what, gate.waiting(),
              gate.running());
        std::set<size_t> items, counts;
        for (const auto& [item, count] : deferrals) items.insert(item), counts.insert(count);
        CHECK(items.size() == deferrals.size() && counts.size() == deferrals.size() && deferrals.size() == gate.deferred_in_all() &&
                  (counts.empty() || (*counts.begin() == 1 && *counts.rbegin() == deferrals.size())),
              "%s: %zu deferral lines for %zu items, counts %zu to %zu, the gate says %zu: each deferral is not named once with its count",
              what, deferrals.size(), items.size(), counts.empty() ? 0 : *counts.begin(), counts.empty() ? 0 : *counts.rbegin(),
              gate.deferred_in_all());
        for (size_t item : items) CHECK(giants.count(item), "%s: item %zu deferred, not a giant", what, item);
    }
};

/// Run until every small item is done while the gate is shut: what is in flight and deferred then; the gate opened after that
static void giants_before_the_game() {
    GiantRun r(200, 4, {10, 11, 12, 13, 14, 15}, 2);
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < r.workers; w++) pool.emplace_back([&r] { r.worker(); });
    const double t0 = now_s();
    while (r.done.load() < 194 && now_s() - t0 < 20) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   // (time for a third giant to start, if the gate let one)
    CHECK(r.done.load() == 194, "giants: %zu of the 194 small items done while two giants were held", r.done.load());
    CHECK(r.in_flight.load() == 2 && r.gate.running() == 2, "giants: %d in flight (the gate says %u) while it was full, expected 2",
          r.in_flight.load(), r.gate.running());
    CHECK(r.gate.waiting() == 4 && r.deferrals.size() == 4, "giants: %zu deferred, %zu lines, expected 4 and 4", r.gate.waiting(),
          r.deferrals.size());
    CHECK(r.small_while_deferred.load() > 100, "giants: only %zu small items built while giants were deferred",
          r.small_while_deferred.load());
    CHECK(r.next.load() == r.total, "giants: next %zu while the workers waited for a place, expected %zu (nothing claimed past it)",
          r.next.load(), r.total);
    r.open.release();
    for (auto& t : pool) t.join();
    r.check("giants", 2);
    CHECK(r.next.load() == r.total + r.workers, "giants: next %zu at the end, expected %zu: each worker out once", r.next.load(),
          r.total + r.workers);
}

/// The same at the end of the order, as the compute programs' giants are (order: the most words last), with the wait: the game
/// starts once only giants run, and the deferred ones are built behind it by the share of workers
static void giants_behind_the_game() {
    GiantRun r(200, 4, {194, 195, 196, 197, 198, 199}, 2);
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < r.workers; w++) pool.emplace_back([&r] { r.worker(); });
    size_t done_at = 0, next_at = 0, waiting_at = 0;
    const double t0 = now_s();
    const bool handed = wait(
        r.done, r.next, r.total, pool.size(), 30, 0.3, Rule::Behind, [] {}, [] { return false; },
        [] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }, now_s, [&] { return r.slots.youngest_s(now_ns()); },
        [&](double) {
            done_at = r.done.load(), next_at = r.next.load(), waiting_at = r.gate.waiting();
            r.behind.start(2);
            r.gate.phase(2);   // (as precompile_run's hand-off: the share's bound, min(2, 2 - 1))
            r.slots.mark_stragglers(now_ns(), [](size_t, double) {});
            if (r.behind.alive() == 0) r.last_out = true;
        });
    const double waited = now_s() - t0;
    CHECK(handed && waited < 5, "giants behind: %s after %.2f s (slow 0.3 s, stall 30 s)", handed ? "handed off" : "not handed off",
          waited);
    CHECK(done_at == 194 && next_at == 200 && waiting_at == 4, "giants behind: handed off at %zu done, %zu handed out, %zu deferred; "
          "expected 194, 200 and 4", done_at, next_at, waiting_at);
    r.open.release();
    for (auto& t : pool) t.join();
    r.check("giants behind", 2);
    CHECK(r.took_behind.load() <= 2, "giants behind: %u workers took items behind the game, its share is 2", r.took_behind.load());
    CHECK(r.last_out.load(), "giants behind: the last worker out behind the game did not say so");
}

/// Behind the game the share is two workers: one giant at a time there (min(4, 2 - 1)), so the other one stays on the small items
/// still to hand out. Before it, four workers: three giants at a time (min(4, 4 - 1)). The hand-off comes by the stall time, with
/// those three giants and one stuck small item holding all four workers and most of the list still to hand out
static void giants_keep_a_worker() {
    std::set<size_t> giants;
    for (size_t g = 40; g < 48; g++) giants.insert(g);
    GiantRun r(200, 4, giants, 4);
    r.stuck = 48;
    CHECK(r.gate.limit() == 3, "keep a worker: %u giants at once among 4 workers, expected 3", r.gate.limit());
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < r.workers; w++) pool.emplace_back([&r] { r.worker(); });
    size_t done_at = 0, next_at = 0, waiting_at = 0;
    unsigned running_at = 0, limit_after = 0;
    const bool handed = wait(
        r.done, r.next, r.total, pool.size(), 1, 0, Rule::Behind, [] {}, [] { return false; },
        [] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }, now_s, [&] { return r.slots.youngest_s(now_ns()); },
        [&](double) {
            done_at = r.done.load(), next_at = r.next.load(), waiting_at = r.gate.waiting(), running_at = r.gate.running();
            r.behind.start(2);
            r.gate.phase(2);
            limit_after = r.gate.limit();
            r.slots.mark_stragglers(now_ns(), [](size_t, double) {});
            r.handed = true;
            if (r.behind.alive() == 0) r.last_out = true;
        });
    r.open.release();
    r.unstick.release();
    for (auto& t : pool) t.join();
    CHECK(handed, "keep a worker: no hand-off while every worker was held");
    CHECK(done_at == 40 && next_at == 49 && running_at == 3 && waiting_at == 5, "keep a worker: handed off at %zu done, %zu handed "
          "out, %u giants in flight, %zu deferred; expected 40, 49, 3 and 5", done_at, next_at, running_at, waiting_at);
    CHECK(limit_after == 1, "keep a worker: %u giants at once behind the game on a share of 2, expected 1", limit_after);
    r.check("keep a worker", 3);
    CHECK(r.behind_peak.load() == 1, "keep a worker: %d giants at once behind the game on a share of 2 workers (1 expected: one "
          "worker stays on the small items)", r.behind_peak.load());
    CHECK(r.small_beside_giants.load() > 20, "keep a worker: %zu small items built behind the game beside a giant, expected most of "
          "the 151 left", r.small_beside_giants.load());
    CHECK(r.took_behind.load() <= 2, "keep a worker: %u workers took items behind the game, its share is 2", r.took_behind.load());
    CHECK(r.last_out.load(), "keep a worker: the last worker out behind the game did not say so");
}

int main() {
    // (1) Start 12's shape: four workers, each held by a giant early in the list, most of the work still to hand out
    {
        Run r(400, 4, {40, 41, 42, 43});
        const Outcome o = go(r, Rule::Classic, 1, 10, 2.5, 2);
        CHECK(!o.handed, "classic: handed off with %zu of 400 handed out (the rule as it was waits for every item to be handed out)",
              o.next_at);
        CHECK(o.waited >= 2.4, "classic: the wait ended after %.2f s, before the giants were let go (2.5 s)", o.waited);
        check_all_built(r, "classic");
    }
    {
        Run r(400, 4, {40, 41, 42, 43});
        const Outcome o = go(r, Rule::Behind, 1, 10, 0, 2);
        CHECK(o.handed, "behind: no hand-off while every worker was held");
        CHECK(o.waited >= 1.0 && o.waited < 2.5, "behind: handed off after %.2f s (stall 1 s)", o.waited);
        CHECK(o.done_at <= 44 && o.next_at <= 48, "behind: handed off at %zu done, %zu handed out (expected about 40 of 400)", o.done_at,
              o.next_at);
        CHECK(o.marked == 4, "behind: %zu items in hand at the hand-off, expected the 4 giants", o.marked);
        check_all_built(r, "behind");
        CHECK(r.took_behind.load() <= 2, "behind: %u workers took items behind the game, its share is 2", r.took_behind.load());
        CHECK(r.took_behind.load() >= 1, "behind: no worker took the rest behind the game");
        CHECK(r.last_out.load(), "behind: the last worker out behind the game did not say so");
        std::set<size_t> named;
        for (const auto& [item, s] : r.stragglers) {
            named.insert(item);
            CHECK(s >= 1.0, "behind: straggler %zu named with %.2f s, it ran past the hand-off", item, s);
        }
        CHECK(named == std::set<size_t>({40, 41, 42, 43}), "behind: %zu stragglers named, expected items 40-43", named.size());
    }
    // (2) Only long compiles left: everything handed out, the last four each running past the slow time; the stall time is long
    {
        Run r(200, 4, {196, 197, 198, 199});
        const Outcome o = go(r, Rule::Behind, 30, 0.5, 0, 2);
        CHECK(o.handed && o.waited < 5, "only slow left: handed off %s after %.2f s (slow 0.5 s, stall 30 s)", o.handed ? "" : "not",
              o.waited);
        CHECK(o.done_at == 196 && o.next_at >= 200, "only slow left: handed off at %zu done, %zu handed out", o.done_at, o.next_at);
        check_all_built(r, "only slow left");
        CHECK(r.stragglers.size() == 4, "only slow left: %zu stragglers named", r.stragglers.size());
    }
    {
        Run r(200, 4, {196, 197, 198, 199});
        const Outcome o = go(r, Rule::Classic, 30, 0.5, 1.5, 2);
        CHECK(!o.handed, "classic, only slow left: handed off before its stall time");
        check_all_built(r, "classic, only slow left");
    }
    // (3) The rule itself
    CHECK(!due(Rule::Classic, 30, 10, 4616, 42234, 160, 150), "classic: start 12 (4,616 of 42,234 handed out, 160 s quiet) handed off");
    CHECK(due(Rule::Behind, 30, 10, 4616, 42234, 160, 150), "behind: start 12 not handed off");
    CHECK(!due(Rule::Behind, 30, 10, 4616, 42234, 29, 150), "behind: handed off before the stall time with items to hand out");
    CHECK(due(Rule::Classic, 30, 10, 42234, 42234, 31, 0.1), "classic: the last stragglers, quiet 31 s, not handed off");
    CHECK(due(Rule::Behind, 30, 10, 42234, 42234, 2, 11), "behind: all handed out, every one running 11 s or more, not handed off");
    CHECK(!due(Rule::Behind, 30, 10, 42234, 42234, 2, 9), "behind: handed off while one running had run under the slow time");
    CHECK(!due(Rule::Behind, 0, 10, 42234, 42234, 999, 999), "behind: RX_VK_PRECOMPILE_STALL_S=0 (wait for all) handed off");
    CHECK(behind_workers(16) == 4 && behind_workers(4) == 2 && behind_workers(0) == 2, "behind_workers: %u %u %u", behind_workers(16),
          behind_workers(4), behind_workers(0));

    // (4) The slow-compile watch: named at the slow time and each doubling, never twice for one crossing; its tag and time at the end
    {
        Watch w;
        Tag t;
        t.key = 0x0123456789abcdefull, t.variant = 0x1111, t.kind = "compute", t.stage = "compute", t.words = 123456;
        const int64_t t0 = 1'000'000'000;
        const uint64_t id = w.begin(t, t0);
        std::vector<double> named;
        const auto at = [&](double s) { w.due(t0 + (int64_t)(s * 1e9), 10, [&](const Tag& g, double secs) {
            CHECK(g.key == t.key && g.words == 123456 && std::string(g.kind) == "compute", "watch: the tag named is not the compile's");
            named.push_back(secs);
        }); };
        for (double s : {5.0, 9.9, 10.0, 15.0, 19.0, 20.5, 39.0, 41.0, 41.5, 400.0}) at(s);
        // (10, 20.5 past 20, 41 past 40, and 400 past 320 once, not at each doubling it passed: 9.9, 15, 19, 39, 41.5 name nothing)
        CHECK(named == std::vector<double>({10.0, 20.5, 41.0, 400.0}), "watch: named %zu times by 400 s, expected at 10, 20.5, 41, 400",
              named.size());
        Tag back;
        const double ran = (double)w.end(id, t0 + 412'000'000'000ll, &back) / 1e9;
        CHECK(ran > 411.9 && ran < 412.1 && back.key == t.key, "watch: end gave %.1f s", ran);
        CHECK(w.running() == 0, "watch: %zu compiles still listed after the end", w.running());
        CHECK(w.due(t0, 0, [](const Tag&, double) {}) == 0, "watch: slow time 0 named a compile");
        // (the slow list: a line, read back; the longest time a program variant had kept)
        const std::string text = slow_line(t, 412.0, true) + slow_line(t, 20.0, false) + "garbage line\n" +
                                 "00000000000000aa 0000000000000001 3.5 10 graphics\n";
        const auto list = slow_parse(text);
        CHECK(list.size() == 2, "slow list: %zu program variants read, expected 2", list.size());
        const auto it = list.find({t.key, t.variant});
        CHECK(it != list.end() && it->second == 412.0, "slow list: the compute variant's time is not its longest, 412 s");
        CHECK(slow_line(t, 412.0, true) == "0123456789abcdef 0000000000001111 412.0 123456 compute\n", "slow list: line %s",
              slow_line(t, 412.0, true).c_str());
    }
    // (5) The order: notes first as they were, then the fallbacks and the computes by their words, the slow last by their seconds
    {
        // (computes 0-3, fallbacks 4-5, notes 6-9; item 1 found slow at 300 s, note 8 at 20 s)
        const std::vector<uint64_t> words = {900, 50, 10, 300, 70, 20, 0, 0, 0, 0};
        const std::vector<double> slow = {0, 300, 0, 0, 0, 0, 0, 0, 20, 0};
        const std::vector<uint32_t> o = order(4, 2, 4, [&](size_t i) { return slow[i]; }, [&](size_t i) { return words[i]; });
        const std::vector<uint32_t> want = {6, 7, 9, 5, 4, 2, 3, 0, 8, 1};
        CHECK(o == want, "order: got %u %u %u %u %u %u %u %u %u %u", o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7], o[8], o[9]);
    }
    // (6) The giant compiles: at most 2 in flight of 6, the rest deferred while the small items go on, each named once with its
    // count, every one built; behind the game too. Then the pieces: the switches, the claim that stops at the end, no bound at 0
    giants_before_the_game();
    giants_behind_the_game();
    giants_keep_a_worker();
    // (the bound of a phase: never every worker, at least one; the precompile's 16 workers and the 4 behind the game on an M4 Max)
    CHECK(Giants::limit_for(4, 16) == 4 && Giants::limit_for(4, 4) == 3 && Giants::limit_for(4, 2) == 1 &&
              Giants::limit_for(4, 1) == 1 && Giants::limit_for(4, 0) == 1 && Giants::limit_for(2, 4) == 2 &&
              Giants::limit_for(0, 16) == 0,
          "limit_for: %u %u %u %u %u %u %u (expected 4 3 1 1 1 2 0)", Giants::limit_for(4, 16), Giants::limit_for(4, 4),
          Giants::limit_for(4, 2), Giants::limit_for(4, 1), Giants::limit_for(4, 0), Giants::limit_for(2, 4), Giants::limit_for(0, 16));
    {
        Giants g(4, 100000, 16);
        const unsigned before = g.limit();
        g.phase(4);
        CHECK(before == 4 && g.limit() == 3, "phase: %u before the game, %u behind it on 4 workers (expected 4 and 3)", before,
              g.limit());
    }
    CHECK(giant_compiles(nullptr) == 4 && giant_compiles("") == 4 && giant_compiles("0") == 0 && giant_compiles("8") == 8,
          "RX_VK_GIANT_COMPILES: %u %u %u %u", giant_compiles(nullptr), giant_compiles(""), giant_compiles("0"), giant_compiles("8"));
    CHECK(giant_words(nullptr) == 100000 && giant_words("250000") == 250000, "RX_VK_GIANT_WORDS: %llu %llu",
          (unsigned long long)giant_words(nullptr), (unsigned long long)giant_words("250000"));
    {
        // (runs of a program variant's notes: [0,2) [2,3) [3,5); taken whole, and nothing past the end, whatever is asked)
        std::atomic<size_t> next{0};
        const std::vector<uint32_t> runs = {2, 2, 3, 5, 5};
        size_t n = 0, a = claim_below(next, runs, 5, &n);
        CHECK(a == 0 && n == 2, "claim_below: first run %zu+%zu", a, n);
        a = claim_below(next, runs, 5, &n);
        CHECK(a == 2 && n == 1, "claim_below: second run %zu+%zu", a, n);
        a = claim_below(next, runs, 5, &n);
        CHECK(a == 3 && n == 2, "claim_below: third run %zu+%zu", a, n);
        for (int k = 0; k < 3; k++) a = claim_below(next, runs, 5, &n);
        CHECK(a == 5 && next.load() == 5, "claim_below: past the end gave %zu, next %zu (expected 5 and 5)", a, next.load());
    }
    {
        Giants off(0, 100000, 4);
        std::atomic<size_t> next{0};
        const std::vector<uint32_t> none;
        size_t at = 0, n = 0, deferred = 0;
        bool held = true;
        for (int k = 0; k < 3; k++) {
            const Giants::Got got = off.next([&](size_t* take) { return claim_below(next, none, 3, take); }, 3,
                                             [](size_t) -> uint64_t { return 900000; }, [&](size_t, size_t) { deferred++; }, &at, &n, &held);
            CHECK(got == Giants::Got::Run && at == (size_t)k && !held, "RX_VK_GIANT_COMPILES=0: item %d not given at once", k);
        }
        CHECK(deferred == 0 && !off.giant(900000), "RX_VK_GIANT_COMPILES=0: %zu deferred", deferred);
    }
    if (fails) {
        std::printf("precompile_handoff: %d failures\n", fails);
        return 1;
    }
    std::printf("precompile_handoff: all checks passed\n");
    return 0;
}
