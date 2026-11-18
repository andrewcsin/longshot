"""Exercise capture-buffer reuse through cap_buf_get. Run python -I -B tests/test_capture_spare_reuse.py."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = (ROOT / "gpu/vk/vk_memory.cpp").read_text()
    harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <vector>
using VkBuffer = unsigned;
using VmaAllocation = void*;
constexpr uint64_t MB = 1ull << 20;
std::mutex cap_free_mu;
struct FreeBuf { VkBuffer buffer; VmaAllocation alloc; void* map; uint64_t size; };
std::vector<FreeBuf> cap_free;
uint64_t cap_free_bytes;
std::vector<uint64_t> warm;
static void cap_prewarm_class(uint64_t size) { warm.push_back(size); }
static int cap_prewarm_busy;
static void logf(const char*, ...) {}
static unsigned driver_allocations;
static bool refuse;
static uint64_t shortfall, budget = UINT64_MAX;
static uint64_t linux_pressure_shortfall() { return shortfall; }
static uint64_t cap_spare_max() { return budget; }
static bool env_on(const char*) { return false; }
static unsigned cap_usage() { return 1; }
static bool create_buffer_cached(uint64_t, unsigned, VkBuffer& b, VmaAllocation& a, void** m, bool) {
    ++driver_allocations;
    if (refuse) return false;
    b = 2; a = *m = &warm; return true;
}
""" + "\n".join(block(source, marker) for marker in (
        "uint64_t cap_buf_size(", "bool cap_spare_oversized(", "bool cap_buf_get(")) + r"""
int main() {
    VkBuffer b = 0;
    VmaAllocation a = nullptr;
    void* m = nullptr;
    uint64_t size = 0;
    cap_free = {{1, &warm, &warm, 128*MB}};
    cap_free_bytes = 128*MB;
    assert(cap_buf_get(4*MB, b, a, m, size) && m);
    assert(size == 4*MB && cap_free_bytes == 128*MB);
    const unsigned before = driver_allocations;
    warm.clear();
    assert(cap_buf_get(110*MB, b, a, m, size) && b == 1 && size == 128*MB);
    assert(cap_free_bytes == 0 && driver_allocations == before);
    assert(std::count(warm.begin(), warm.end(), 128*MB) == 1);
    // A stream needs 40 MB. The 192 MB spare is held for a larger demand.
    cap_free = {{5, &warm, &warm, 192*MB}};
    cap_free_bytes = 192*MB;
    warm.clear();
    assert(cap_buf_get(40*MB, b, a, m, size) && size == 64*MB && cap_free.size() == 1);
    assert(std::count(warm.begin(), warm.end(), 64*MB) == 1);
    // If memory is tight, the exact same oversized spare remains usable.
    cap_free = {{3, &warm, &warm, 64*MB}};
    cap_free_bytes = 64*MB;
    refuse = true;
    assert(cap_buf_get(3*MB, b, a, m, size) && b == 3 && size == 64*MB);
    assert(cap_free.empty() && cap_free_bytes == 0);
    assert(!cap_buf_get(3*MB, b, a, m, size));
    refuse = false;
    for (int i = 0; i < 2; ++i) {
        shortfall = i == 0 ? MB : 0;
        budget = i == 0 ? UINT64_MAX : 32*MB;
        cap_free = {{4, &warm, &warm, 32*MB}};
        cap_free_bytes = 32*MB;
        const unsigned count = driver_allocations;
        assert(cap_buf_get(2*MB, b, a, m, size) && b == 4 && cap_free.empty());
        assert(driver_allocations == count);
        warm.clear();
        assert(cap_buf_get(40*MB, b, a, m, size) && size == 64*MB);
        assert(warm.empty());
    }

}
"""
    # Hold a real prewarm worker inside its allocator while a retirement or pressure
    # sample arrives. The release path and worker accounting are the production ones.
    worker = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>
using VkBuffer = unsigned;
using VmaAllocation = void*;
constexpr unsigned VK_NULL_HANDLE = 0;
constexpr uint64_t MB = 1ull << 20;
struct FreeBuf { VkBuffer buffer; VmaAllocation alloc; void* map; uint64_t size; };
std::vector<FreeBuf> cap_free;
std::mutex cap_free_mu, gate;
std::condition_variable cap_workers_done, gate_cv;
std::atomic<bool> cap_shutting_down{false};
std::atomic<uint64_t> shortfall{0};
uint64_t cap_reserved_bytes, cap_free_bytes;
int cap_prewarm_busy;
bool cap_prewarm_class_busy[4], entered, finish;
std::atomic<unsigned> destroyed{0};
static uint64_t spare_limit = 64*MB;
static uint64_t cap_spare_max() { return spare_limit; }
static uint64_t linux_pressure_shortfall() { return shortfall.load(); }
static int buffers[64];
static VkBuffer last_destroyed;
static void destroy_buffer(VkBuffer b, VmaAllocation a) {
    assert(a == (b < 10 ? static_cast<void*>(&gate) : static_cast<void*>(&buffers[b])));
    last_destroyed = b;
    ++destroyed;
}
static bool env_on(const char*) { return false; }
static unsigned cap_usage() { return 1; }
static void logf(const char*, ...) {}
static bool create_buffer_cached(uint64_t, unsigned, VkBuffer& b, VmaAllocation& a, void** m, bool) {
    std::unique_lock lk(gate);
    entered = true;
    gate_cv.notify_all();
    gate_cv.wait(lk, [] { return finish; });
    b = 2; a = *m = &gate; return true;
}
""" + "\n".join(block(source, marker) for marker in (
        "void cap_buf_free(", "void cap_exit_note(", "int cap_prewarm_index(",
        "void cap_spare_make(", "bool cap_spare_oversized(", "void cap_prewarm_class(")) + r"""
int main() {
    {
        std::lock_guard lk(cap_free_mu);
        cap_prewarm_class(64*MB);
        cap_prewarm_class(32*MB);
        assert(cap_prewarm_busy == 1 && cap_reserved_bytes == 64*MB);
    }
    {
        std::unique_lock lk(gate);
        gate_cv.wait(lk, [] { return entered; });
    }
    cap_buf_free(1, &gate, &gate, 8*MB);
    assert(destroyed == 1);
    shortfall = MB;
    {
        std::lock_guard lk(gate);
        finish = true;
        gate_cv.notify_all();
    }
    {
        std::unique_lock lk(cap_free_mu);
        while (cap_prewarm_busy) cap_workers_done.wait_for(lk, std::chrono::milliseconds(10));
        assert(destroyed == 2 && cap_reserved_bytes == 0 && cap_free.empty());
        cap_prewarm_class(32*MB);
        assert(cap_prewarm_busy == 0);
    }
    // A Field stream retires an expensive buffer into a pool filled by ordinary submits.
    shortfall = 0;
    spare_limit = 256*MB;
    for (unsigned i = 0; i < 12; ++i) cap_buf_free(10+i, &buffers[10+i], &gate, 4*MB);
    cap_buf_free(30, &buffers[30], &gate, 128*MB);
    auto count_size = [](uint64_t n) {
        return std::count_if(cap_free.begin(), cap_free.end(),
                             [=](const FreeBuf& f) { return f.size == n; });
    };
    assert(cap_free.size() == 12 && count_size(128*MB) == 1 && count_size(4*MB) == 11);
    assert(cap_free_bytes == 172*MB && destroyed == 3 && last_destroyed >= 10 && last_destroyed < 22);
    for (const auto& f : cap_free) {
        assert(f.buffer != last_destroyed && f.alloc == &buffers[f.buffer]);
        if (f.size == 128*MB) assert(f.buffer == 30);
    }
    // Neither a second copy of that class nor a retirement under pressure can grow the pool.
    cap_buf_free(31, &buffers[31], &gate, 128*MB);
    shortfall = MB;
    cap_buf_free(32, &buffers[32], &gate, 64*MB);
    assert(cap_free_bytes == 172*MB && count_size(128*MB) == 1 && destroyed == 5);
    shortfall = 0;
    spare_limit = 180*MB;
    cap_buf_free(33, &buffers[33], &gate, 64*MB);
    assert(cap_free_bytes == 172*MB && destroyed == 6);
    // Actual prewarm selection must agree with what the submit thread will accept.
    cap_free = {{40, &buffers[40], &gate, 192*MB}};
    cap_free_bytes = 192*MB;
    {
        std::lock_guard lk(gate);
        entered = false;
        finish = false;
    }
    {
        std::lock_guard lk(cap_free_mu);
        spare_limit = 255*MB;
        cap_prewarm_class(64*MB);
        assert(cap_prewarm_busy == 0);
        spare_limit = 256*MB;
        cap_prewarm_class(64*MB);
        cap_prewarm_class(64*MB);
        assert(cap_prewarm_busy == 1 && cap_reserved_bytes == 64*MB);
    }
    {
        std::lock_guard lk(gate);
        finish = true;
        gate_cv.notify_all();
    }
    {
        std::unique_lock lk(cap_free_mu);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (cap_prewarm_busy && std::chrono::steady_clock::now() < deadline)
            cap_workers_done.wait_for(lk, std::chrono::milliseconds(10));
        assert(!cap_prewarm_busy);   // Windows workers complete without notifying on process exit.
        assert(cap_free_bytes == 256*MB && count_size(64*MB) == 1);
        spare_limit = 512*MB;
        cap_prewarm_class(32*MB);   // The 64 MB spare is usable for this class.
        assert(!cap_prewarm_busy);
    }
}
"""
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder)
        for program in (harness, worker):
            (path / "test.cpp").write_text(program)
            exe = path / "test.exe"
            subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
                            str(path / "test.cpp"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=15)


if __name__ == "__main__":
    main()
