#include <algorithm>
#include <cassert>
#include <cstdint>
#include <utility>
#include <vector>
#include "@ROOT@/gpu/vk/gpu_write_history.h"

using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;
constexpr uint64_t kPageShift = 12, kRegionPages = 512, kPages = 512;
uint64_t region_gen[1] = {}, pages[kPages] = {};
uint64_t page_gen(uint64_t p) { return pages[p]; }
@SCAN@

int main() {
    // CPU write followed by GPU write on the same page must remain dirty.
    pages[1] = region_gen[0] = 2;
    pages[1] = region_gen[0] = 3;
    Ranges dirty;
    memory_written_runs(4096, 4096, 1, dirty);
    assert((dirty == Ranges{{0, 4096}}));
    // A write after the scan's snapshot must still be found on the next scan.
    const uint64_t snapshot = 3;
    dirty.clear();
    memory_written_runs(8192, 4096, snapshot, dirty);
    assert(dirty.empty());
    pages[2] = region_gen[0] = 4;
    memory_written_runs(8192, 4096, snapshot, dirty);
    assert((dirty == Ranges{{0, 4096}}));

    mkwvk::GpuWriteHistory history;
    history.keep_parts(true);
    history.watch(1, 100, 200);
    history.drew(1, 100, 200, 1);
    history.record(100, 150, 2);
    history.record(150, 200, 3);
    history.complete(2);
    Ranges out;
    assert(history.newest(100, 200, 1) == 2);
    assert(history.parts_since(100, 200, 0, 1, out));
    assert((out == Ranges{{100, 150}}));
    history.taken(1, 100, 200, 2);
    assert(history.newest(100, 200, 1) == 0);
    history.complete(3);
    assert(history.newest(100, 200, 1) == 3);
    assert(history.parts_since(100, 200, 2, 1, out));
    assert((out == Ranges{{150, 200}}));
    history.taken(1, 100, 200, 3);
    assert(history.newest(100, 200, 1) == 0);

    history.record(300, 350, 4);
    history.record(350, 400, 5);
    history.complete(4);
    assert(history.parts_since(300, 400, 0, 0, out));
    assert((out == Ranges{{300, 350}}));
    history.complete(5);
    assert(history.parts_since(300, 400, 4, 0, out));
    assert((out == Ranges{{350, 400}}));
}
