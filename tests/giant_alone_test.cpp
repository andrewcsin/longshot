// gpu/vk/precompile_handoff.h's heavy compiles (heavy_compile, Giants' run alone; reports/2026-11-15-giant-compile-2.md), as
// vk_draw.cpp's behind_worker drives them under dev.fixes.compiler_service (MoltenVK). No GPU: threads stand for the precompile's
// workers.
// - the defaults and the measure: run 31's three giants (8,013 x 2,276 and 7,982 x 2,316 chains x words) heavy, every other module
//   noted in runs 23-31 (5.4M at most) not; the 1.09M-word mesh fallbacks heavy by size; 0 turns either off;
// - one claimed while others run: deferred (said once), nothing new taken, the runs in flight drain, then it runs alone, the next
//   one only after it has left; giants deferred before it wait behind it;
// - it waits while play's giant is in flight or play waits for a compile, while the hold lasts, and at critical memory pressure;
// - sixteen workers over 400 items with heavy ones among them: every item built once, nothing else in flight while a heavy one
//   runs, at most limit giants at once otherwise, no worker left waiting;
// - next() without heavy_of is the gate as before. tests/test_giant_alone.py.
#include "precompile_handoff.h"
#include "private_memory.h"
#include "system_memory.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

using namespace precompile_handoff;
using private_memory::local_weight;

static int fails = 0;
#define CHECK(c, ...)                                                                                                                \
    do {                                                                                                                             \
        if (!(c)) {                                                                                                                  \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                         \
            std::printf(__VA_ARGS__);                                                                                                \
            std::printf("\n");                                                                                                       \
            fails++;                                                                                                                 \
        }                                                                                                                            \
    } while (0)

static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

/// A precompile's order: each item's words and whether it is heavy, handed out through Giants as behind_worker does
struct Order {
    std::vector<uint64_t> words;
    std::vector<bool> heavy;
    std::atomic<size_t> next{0};
    std::vector<uint32_t> runs;
    std::vector<size_t> deferred;
    Giants::Got take(Giants& g, size_t* at, bool* held, bool* alone) {
        size_t n = 0;
        return g.next([&](size_t* t) { return claim_below(next, runs, words.size(), t); }, words.size(),
                      [&](size_t i) { return words[i]; }, [&](size_t i) { return (bool)heavy[i]; },
                      [&](size_t i, size_t) { deferred.push_back(i); }, at, &n, held, alone);
    }
};

/// (1) The defaults and the measure
static void defaults() {
    CHECK(heavy_weight(nullptr) == 10000000 && heavy_weight("") == 10000000 && heavy_weight("0") == 0 && heavy_weight("5") == 5,
          "RX_VK_HEAVY_WEIGHT not taken");
    CHECK(heavy_words(nullptr) == 1000000 && heavy_words("0") == 0, "RX_VK_HEAVY_WORDS not taken");
    const uint64_t w31a = local_weight(8013, 9104), w31b = local_weight(7982, 9264), ecbb = local_weight(2848, 7472),
                   b4b1 = local_weight(2425, 7680), m1 = local_weight(2892, 7472);
    CHECK(w31a == 8013ull * 2276 && w31b == 7982ull * 2316, "the weights: %llu %llu", (unsigned long long)w31a, (unsigned long long)w31b);
    const uint64_t W = heavy_weight(nullptr), N = heavy_words(nullptr);
    CHECK(heavy_compile(w31a, 346889, W, N) && heavy_compile(w31b, 463330, W, N), "run 31's giants not heavy");
    CHECK(!heavy_compile(ecbb, 536158, W, N) && !heavy_compile(b4b1, 563834, W, N), "a module that compiles in 17-27 s heavy");
    CHECK(heavy_compile(m1, 1087093, W, N) && !heavy_compile(m1, 1087093, W, 0), "the 1.09M-word mesh fallbacks by size");
    CHECK(!heavy_compile(w31a, 346889, 0, 0), "RX_VK_HEAVY_WEIGHT=0 RX_VK_HEAVY_WORDS=0: still heavy");
    CHECK(!heavy_compile(local_weight(141, 3456), 555383, W, N), "184791cd (141 chains) heavy");
}

/// (2) One worker's view: a heavy one claimed while two runs are in flight is deferred, nothing new is taken until they have left,
/// then it runs alone; the others wait until it has left, then the order goes on, the giant deferred meanwhile included
static void drains_then_alone() {
    Board board(100);
    Giants g(4, 100, 16);
    g.share(&board);
    Order o;
    o.words = {50, 60, 500, 70, 600};
    o.heavy = {false, false, true, false, false};
    size_t a = 99, b = 99, at = 99;
    bool held = false, alone = false;
    CHECK(o.take(g, &a, &held, &alone) == Giants::Got::Run && a == 0 && !held && !alone, "the first small item");
    CHECK(o.take(g, &b, &held, &alone) == Giants::Got::Run && b == 1 && g.in_flight() == 2, "the second small item");
    Giants::Got got = o.take(g, &at, &held, &alone);
    CHECK(got == Giants::Got::Wait && o.deferred.size() == 1 && o.deferred[0] == 2 && g.alone_waiting(),
          "a heavy one with two in flight: not deferred (got %d, %zu deferred)", (int)got, o.deferred.size());
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Wait && o.next.load() == 3, "something new taken while a heavy one waits");
    g.run_left(false);
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Wait, "a heavy one started with one run in flight");
    g.run_left(false);
    got = o.take(g, &at, &held, &alone);
    CHECK(got == Giants::Got::Run && at == 2 && held && alone && board.giants() == 1 && g.in_flight() == 1 && g.alone_running(),
          "drained: the heavy one not run alone (got %d at %zu held %d alone %d)", (int)got, at, (int)held, (int)alone);
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Wait && o.next.load() == 3, "something taken while a heavy one runs alone");
    g.end(), g.run_left(true);
    CHECK(!g.alone_running() && g.in_flight() == 0 && board.giants() == 0 && g.alone_runs() == 1, "the heavy one did not leave");
    got = o.take(g, &at, &held, &alone);
    CHECK(got == Giants::Got::Run && at == 3 && !alone, "after it, the order did not go on (got %d at %zu)", (int)got, at);
    got = o.take(g, &at, &held, &alone);
    CHECK(got == Giants::Got::Run && at == 4 && held && !alone, "a giant after it not taken beside a small item");
    g.end(), g.run_left(false), g.run_left(false);
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::None && g.in_flight() == 0, "nothing left: not None");
}

/// (3) A heavy one waits while play's giant is in flight, while play waits for a compile, while the hold lasts, and while the
/// memory pressure is critical, the other runs going on meanwhile (no drain for it yet); it goes once each has passed
static void waits_for_play_hold_memory() {
    Board board(100);
    Giants g(4, 100, 16);
    g.share(&board);
    g.phase(4);
    SystemMemory m;
    m.known = true, m.level = 4, m.available_mb = 900, m.physical_mb = 65536, m.footprint_mb = 10000;
    std::mutex mu;
    g.memory(16384, [&] { std::lock_guard lk(mu); return m; }, [](const MemoryTurn&) {});
    Order o;
    o.words = {500, 50};
    o.heavy = {true, false};
    size_t at = 99;
    bool held = false, alone = false;
    Giants::Got got = o.take(g, &at, &held, &alone);
    CHECK(got == Giants::Got::Run && at == 1 && !alone && g.alone_waiting() && o.deferred.size() == 1,
          "critical: the small item behind a heavy one kept back (got %d at %zu)", (int)got, at);
    g.run_left(false);
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Wait && g.alone_waiting(), "critical: a heavy one started");
    {
        std::lock_guard lk(mu);
        m.level = 2, m.available_mb = 9000;   // (warning, short of a room: none in flight, so a giant may start)
    }
    const Board::Span s = board.play_begin(500);   // (play's giant in flight)
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Wait, "a heavy one started beside play's giant");
    board.play_end(s);
    board.want();
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Wait, "a heavy one started while play waits for a compile");
    board.unwant();
    g.hold();
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Wait, "a heavy one started during the hold");
    g.release();
    CHECK(o.take(g, &at, &held, &alone) == Giants::Got::Run && at == 0 && alone, "everything passed: the heavy one did not start");
    g.end(), g.run_left(true);
}

/// (4) Sixteen workers over 400 items, some giants and six heavy ones: every item built once; nothing else in flight while a heavy
/// one runs; giants at most the limit at once; every worker leaves
static void workers_build_everything() {
    Board board(100000);
    Giants g(4, 100000, 16);
    g.share(&board);
    Order o;
    for (size_t i = 0; i < 400; i++) {
        const bool heavy = i % 67 == 13;
        o.words.push_back(heavy ? 350000 : i % 9 == 0 ? 150000 + i : 500 + i);
        o.heavy.push_back(heavy);
    }
    size_t heavy_n = 0;
    for (bool h : o.heavy) heavy_n += h;
    std::vector<std::atomic<int>> built(o.words.size());
    std::atomic<int> in_flight{0}, giants{0}, beside_heavy{0}, giant_peak{0};
    std::atomic<bool> heavy_running{false};
    std::mutex dmu;
    std::vector<std::thread> workers;
    for (int w = 0; w < 16; w++)
        workers.emplace_back([&] {
            for (;;) {
                size_t at = 0, n = 0;
                bool held = false, alone = false;
                const Giants::Got got = g.next([&](size_t* t) { return claim_below(o.next, o.runs, o.words.size(), t); },
                                               o.words.size(), [&](size_t i) { return o.words[i]; },
                                               [&](size_t i) { return (bool)o.heavy[i]; },
                                               [&](size_t i, size_t) {
                                                   std::lock_guard lk(dmu);
                                                   o.deferred.push_back(i);
                                               },
                                               &at, &n, &held, &alone);
                if (got == Giants::Got::None) return;
                if (got == Giants::Got::Wait) {
                    sleep_ms(1);
                    continue;
                }
                const int f = ++in_flight;
                if (alone) {
                    if (f != 1) beside_heavy++;
                    heavy_running = true;
                } else if (heavy_running) {
                    beside_heavy++;
                }
                if (held) {
                    const int k = ++giants;
                    int p = giant_peak.load();
                    while (k > p && !giant_peak.compare_exchange_weak(p, k)) {}
                }
                sleep_ms(alone ? 8 : held ? 4 : 1);
                for (size_t k = at; k < at + n; k++) built[k]++;
                if (alone) heavy_running = false;
                if (held) giants--, g.end();
                in_flight--;
                g.run_left(alone);
            }
        });
    for (std::thread& t : workers) t.join();
    size_t once = 0;
    for (auto& b : built) once += b.load() == 1;
    CHECK(once == o.words.size(), "%zu of %zu items built once", once, o.words.size());
    CHECK(beside_heavy.load() == 0, "%d runs in flight beside a heavy one", beside_heavy.load());
    CHECK(g.alone_runs() == heavy_n, "%zu heavy ones run alone, %zu heavy", g.alone_runs(), heavy_n);
    CHECK(giant_peak.load() <= (int)g.limit(), "giants in flight %d, limit %u", giant_peak.load(), g.limit());
    CHECK(g.in_flight() == 0 && g.running() == 0 && board.giants() == 0 && !g.alone_waiting(), "left in flight");
    std::printf("workers: %zu items built once, %zu heavy run alone, %zu deferred, peak %d giants\n", once, g.alone_runs(),
                o.deferred.size(), giant_peak.load());
}

/// (5) next() without heavy_of: no run is heavy, the bound as before
static void as_before() {
    Giants g(4, 100, 16);
    std::atomic<size_t> next{0};
    std::vector<uint32_t> runs;
    std::vector<uint64_t> words = {500, 600};
    size_t at = 0, n = 0;
    bool held = false;
    const auto take = [&] {
        return g.next([&](size_t* t) { return claim_below(next, runs, words.size(), t); }, words.size(),
                      [&](size_t i) { return words[i]; }, [](size_t, size_t) {}, &at, &n, &held);
    };
    CHECK(take() == Giants::Got::Run && held && take() == Giants::Got::Run && held && g.running() == 2 && g.alone_runs() == 0,
          "the gate without heavy ones changed");
    g.end(), g.end();
}

int main() {
    defaults();
    drains_then_alone();
    waits_for_play_hold_memory();
    workers_build_everything();
    as_before();
    if (fails) {
        std::printf("%d failures\n", fails);
        return 1;
    }
    std::printf("PASS giant_alone_test\n");
    return 0;
}
