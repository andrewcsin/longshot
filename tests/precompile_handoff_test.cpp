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
    if (fails) {
        std::printf("precompile_handoff: %d failures\n", fails);
        return 1;
    }
    std::printf("precompile_handoff: all checks passed\n");
    return 0;
}
