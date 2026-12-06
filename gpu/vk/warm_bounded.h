// (longshot) Work done one item at a time on a few threads, each item made, used and let go before the thread takes the
// next: no more than `threads` items are alive at once, however many there are (vk_draw.cpp precompile_warm: every noted
// pipeline built into the pipeline cache and destroyed, where keeping them all ready needs more memory than some PCs have).
// tests/test_warm_bounded.py.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <thread>
#include <vector>

namespace warm_bounded {

/// work(i) for every i < n, on up to `threads` threads (at least one), each call finished before its thread takes another
/// item. stop(): asked before each item; once true no new item is taken. tick(done): called on the calling thread about
/// every 50 ms while the others work, and once at the end. Returns how many items were done
template <class Work, class Stop, class Tick>
size_t run(size_t n, unsigned threads, Work&& work, Stop&& stop, Tick&& tick) {
    std::atomic<size_t> next{0}, done{0};
    std::atomic<unsigned> busy{0};
    const auto worker = [&] {
        for (;;) {
            if (stop()) break;
            const size_t i = next.fetch_add(1);
            if (i >= n) break;
            work(i);
            done.fetch_add(1);
        }
        busy.fetch_sub(1);
    };
    const unsigned count = n ? (unsigned)std::min<size_t>(threads ? threads : 1, n) : 0;
    busy = count;
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < count; t++) pool.emplace_back(worker);
    while (busy.load()) {
        tick(done.load());
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    for (std::thread& t : pool) t.join();
    tick(done.load());
    return done.load();
}


/// Whether a warm may leave the marker that says every noted pipeline is in the pipeline cache (longshot_pipelines.bin.built),
/// after which a start loads at create calls and builds nothing itself. Only a warm that got to its end. The preparation's own
/// process (prepare_only: --prepare-shaders) leaves it too, unless prepare_leaves is false (RX_VK_PREPARE_LEAVES_MARKER=0):
/// with the driver's own cache the play process uses, the cache the preparation writes answers every ask of the play that
/// follows (NVIDIA 621.47, Windows: 39,334 of 39,334 at its first start, none compiled; the first start 28 s to the title
/// without the marker, 5.4 s with it), and every marked start asks a sample of the caches first (vk_draw.cpp
/// notes_lost_by_driver) and builds them again before the title when they lost them (a driver update, an emptied or another
/// folder of the driver's: 0 of 48). The preparation left none before: the "0 of 32" that decided it came from a preparation and
/// a play with two different NVIDIA cache folders
inline bool leaves_marker(bool prepare_only, bool prepare_leaves, bool got_to_the_end, bool stopped) {
    return (!prepare_only || prepare_leaves) && got_to_the_end && !stopped;
}
} // namespace warm_bounded
