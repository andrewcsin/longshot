"""The sparse mirrors' blocks are made in a pool of 8 MB blocks of their own, not in VMA's default blocks.

A sparse mirror (RX_VK_MIRROR_SPARSE) is 64 KB blocks of device memory bound where a game pool is and given back as it
cools: 14,000 of them (1 GB) in Hyrule Field, 4,136 given back in a minute. Made in the default blocks (32 MB on a card of 8 GB
or less, 64 above) beside the whole mirrors, the shadows and the staging buffers, each one given back left a hole in a block
that stayed, as VMA gives a block back only when none of its allocations is left: 0.19-0.33 GB of free space in 55-100 ranges
there, with 6 GB of VRAM simulated at 1920x1080 (the driver's count of the process: 85-86 % of what it allows). In blocks of
their own 8 MB wide the default blocks hold 0.01 GB free and the pool 0.16 GB.

This compiles the real alloc_sparse_block() and sparse_blocks_pool() of gpu/vk/vk_vma.cpp against a stand-in allocator and checks
which pool each block is asked from. No GPU or game.

python -I -B tests/test_sparse_blocks_pool.py [--cxx g++] [--source /path/to/source/tree]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


FIXTURE = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include "memory_priority.h"
constexpr int VK_SUCCESS = 0, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2;
constexpr uint32_t VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 1, VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT = 2;
#define VK_NULL_HANDLE nullptr
using VkResult = int;
using VkDeviceSize = uint64_t;
using VkDeviceMemory = void*;
struct VkMemoryRequirements { VkDeviceSize size, alignment; uint32_t memoryTypeBits; };
struct VmaAllocationCreateInfo { uint32_t flags{}, requiredFlags{}; float priority{}; struct Pool* pool{}; };
struct VmaPoolCreateInfo { uint32_t memoryTypeIndex{}; uint64_t blockSize{}; size_t minBlockCount{}; float priority{}; };
struct Pool { VmaPoolCreateInfo info; };
using VmaPool = Pool*;
struct Allocation { VmaPool pool; uint64_t size; };
using VmaAllocation = Allocation*;
struct VmaAllocationInfo { VkDeviceMemory deviceMemory{}; uint64_t offset{}; };
struct { bool memory_budget = true; } dev;
int vma, pool_calls, find_calls;
bool fail_pool;
Pool pools[4]{};
Allocation allocations[64]{};
int made;
uint32_t allocated_bytes_counted;
const char* block_env;
const char* test_getenv(const char* name) { return !std::strcmp(name, "RX_VK_SPARSE_BLOCK_MB") ? block_env : nullptr; }
#define getenv test_getenv
void logf(const char*, ...) {}
const memory_priority::Tiers& memory_tiers() { static const memory_priority::Tiers t{}; return t; }
// (the memory types the stand-in driver has: 5, for a request that allows it; else the first one of the request's bits)
int vmaFindMemoryTypeIndex(int, uint32_t bits, const VmaAllocationCreateInfo* info, uint32_t* type) {
    find_calls++;
    if (!(info->requiredFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) || !bits) return -1;
    *type = bits >> 5 & 1 ? 5 : 0;
    return VK_SUCCESS;
}
int vmaCreatePool(int, const VmaPoolCreateInfo* info, VmaPool* pool) {
    pool_calls++;
    if (fail_pool) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    pools[0].info = *info;
    *pool = &pools[0];
    return VK_SUCCESS;
}
int vmaAllocateMemory(int, const VkMemoryRequirements* r, const VmaAllocationCreateInfo* ai, VmaAllocation* out, VmaAllocationInfo* info) {
    allocations[made] = {ai->pool, r->size};
    *out = &allocations[made++];
    info->deviceMemory = out, info->offset = 0;
    return VK_SUCCESS;
}
void buffer_count(VmaAllocation, bool made_now) { allocated_bytes_counted += made_now; }
VmaPool sparse_pool{};
uint32_t sparse_pool_type = UINT32_MAX;
@FUNCTIONS@
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %s: %s\n", argv[1], #x); return 1; } } while (0)
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const char* c = argv[1];
    if (!std::strcmp(c, "off")) block_env = "0";
    if (!std::strcmp(c, "sized")) block_env = "4";
    fail_pool = !std::strcmp(c, "failed-pool");
    const VkMemoryRequirements req{65536, 65536, 1u << 5 | 1u};
    const VkMemoryRequirements elsewhere{65536, 65536, 1u << 2};
    for (int i = 0; i < 3; i++) {
        VmaAllocation a{};
        VkDeviceMemory m{};
        uint64_t off{};
        CHECK(alloc_sparse_block(req, a, m, off));
    }
    const bool in_pool = std::strcmp(c, "off") && std::strcmp(c, "failed-pool");
    // (the blocks are 64 KB of the request, from the pool when there is one: one pool made for all of them, not one a block)
    CHECK(made == 3 && pool_calls == (std::strcmp(c, "off") ? 1 : 0));
    for (int i = 0; i < 3; i++) CHECK(allocations[i].pool == (in_pool ? &pools[0] : nullptr) && allocations[i].size == 65536);
    if (in_pool) {
        CHECK(pools[0].info.blockSize == (std::strcmp(c, "sized") ? 8ull << 20 : 4ull << 20));
        CHECK(pools[0].info.memoryTypeIndex == 5 && pools[0].info.minBlockCount == 0);
        // (the priority VMA's own blocks get: no pool left at its zero, the lowest)
        CHECK(pools[0].info.priority == memory_tiers().rest);
        // (a buffer that cannot use the pool's memory type is not given its blocks)
        VmaAllocation a{};
        VkDeviceMemory m{};
        uint64_t off{};
        CHECK(alloc_sparse_block(elsewhere, a, m, off));
        CHECK(allocations[3].pool == nullptr && pool_calls == 1);
    }
    std::printf("PASS sparse blocks: %s\n", c);
}
'''


def compile_fixture(source, cxx, tmp):
    vma = (source / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    functions = []
    for marker in ("static VmaPool sparse_blocks_pool(", "bool alloc_sparse_block("):
        if marker in vma:
            functions.append(block(vma, marker))
    fixture = tmp / "sparse.cpp"
    fixture.write_text(FIXTURE.replace("@FUNCTIONS@", "\n".join(functions)), encoding="utf-8")
    exe = tmp / "sparse"
    subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(source / "gpu/vk"),
                    str(fixture), "-o", str(exe)], check=True)
    return exe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--source", type=Path, default=ROOT, help="source tree whose alloc_sparse_block is tested")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="sparse-blocks-") as tmp:
        exe = compile_fixture(args.source.resolve(), args.cxx, Path(tmp))
        failures = sum(subprocess.run([str(exe), case]).returncode != 0 for case in ("default", "off", "sized", "failed-pool"))
        if failures:
            raise SystemExit(f"{failures} sparse block cases failed")


if __name__ == "__main__":
    main()
