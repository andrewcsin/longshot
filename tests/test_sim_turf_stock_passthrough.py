"""Simulated-turf lists stay on the game's own buffer while at stock capacity, avoiding ~28 MB of duplicate private VRAM
and ~14.4 MB/frame of mirror copies + ALL_COMMANDS barriers in areas where demand fits stock.

python -I -B tests/test_sim_turf_stock_passthrough.py [--cxx clang++]

Cuts SimTurfPrivate, sim_turf_reap, sim_turf_retire, sim_turf_resize, sim_turf_observe, sim_turf_bound_result, and
sim_turf_private_binding out of gpu/vk/vk_draw.cpp, builds them against gpu/vk/sim_turf_capacity.h with stand-in Vulkan
handles, and exercises:
  1. Initial creator + reader bindings at stock capacity: 0 private allocations, returns VK_NULL_HANDLE, sim_turf_bound() empty.
  2. High demand (>= 7/8 stock): promotes to a private buffer, populates sim_turf_bound(), reader sees the private buffer.
  3. 600 quiet frames (demand 0): shrinks back to stock, retires the private buffer, returns to game's own buffer.
  4. sim_turf_sample_demand narrows its post-copy barrier to HOST_BIT | COMPUTE_SHADER_BIT (with only HOST_READ_BIT
     access, preserving the COPY -> COMPUTE WAR execution dependency) when mirrors.empty().
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_set>
#include <vector>
#include "sim_turf_capacity.h"

using VkBuffer = void*;
using VmaAllocation = void*;
using VkDeviceSize = uint64_t;
using VkBufferUsageFlags = uint32_t;
#define VK_NULL_HANDLE nullptr
#define VK_WHOLE_SIZE (~uint64_t{0})
#define VK_BUFFER_USAGE_STORAGE_BUFFER_BIT 1u
#define VK_BUFFER_USAGE_TRANSFER_SRC_BIT 2u
#define TLS_OBJECT(name, ...) static __VA_ARGS__& name() { thread_local __VA_ARGS__ v; return v; }

struct VkDescriptorBufferInfo {
    VkBuffer buffer;
    VkDeviceSize offset;
    VkDeviceSize range;
};

namespace Shader {
inline constexpr uint32_t kSimTurfStorageBit = 0x80000000u;
inline constexpr uint32_t kSimTurfStoragePool = 0x40000000u;
inline constexpr uint32_t kSimTurfStorageCreator = 0x20000000u;
namespace Optimization {
inline constexpr uint32_t kSimTurfBladeCap = 143360;
inline constexpr uint32_t kSimTurfPoolCap = 138240;
inline constexpr uint32_t kSimTurfListHeader = 64;
}
}

namespace mkwvk {
struct {
    struct {
        struct {
            uint64_t maxStorageBufferRange = 1ull << 30;
            uint32_t maxComputeWorkGroupCount[3] = {65535, 65535, 65535};
        } limits;
    } props;
    uint32_t max_mesh_groups = 65535;
    bool uses_mesh_fallback(bool) const { return false; }
} dev;

static uint64_t g_frame = 0;
static uint64_t g_timeline = 0;
static uint64_t g_retire = 1;
static int g_alloc_calls = 0;
static int g_destroy_calls = 0;
static bool g_fail_alloc = false;
static uintptr_t g_next_handle = 0x1000;

uint64_t texture_frame_no() { return g_frame; }
uint64_t vk_timeline_completed() { return g_timeline; }
uint64_t vk_retirement_value() { return g_retire++; }
bool env_on_or(const char* name, int d) {
    const char* v = std::getenv(name);
    return v ? std::atoi(v) != 0 : d != 0;
}
template <typename... Args> void logf(const char*, Args...) {}

bool create_device_buffer(uint64_t, VkBufferUsageFlags, VkBuffer& buf, VmaAllocation& mem) {
    g_alloc_calls++;
    if (g_fail_alloc) return false;
    buf = reinterpret_cast<VkBuffer>(g_next_handle += 0x100);
    mem = reinterpret_cast<VmaAllocation>(g_next_handle + 8);
    return true;
}
void destroy_buffer(VkBuffer, VmaAllocation) { g_destroy_calls++; }

@SIM_TURF_SECTION@
} // namespace mkwvk

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
    using namespace mkwvk;
    sim_turf_monitor_ready = true;
    constexpr uint64_t salign = 256;

    if (!sim_turf_adaptive()) {
        // RX_VK_SIM_TURF_ADAPTIVE=0 kill-switch: allocates a stock-sized private buffer immediately on creator.
        for (const bool pool : {false, true}) {
            sim_turf_private[pool].clear();
            sim_turf_retired.clear();
            sim_turf_bound().clear();
            g_alloc_calls = 0;
            g_destroy_calls = 0;
            g_fail_alloc = false;
            g_frame = 0;

            const uint32_t stock = pool ? Shader::Optimization::kSimTurfPoolCap : Shader::Optimization::kSimTurfBladeCap;
            const uint32_t enc_creator = Shader::kSimTurfStorageBit | (pool ? Shader::kSimTurfStoragePool : 0u) |
                                         Shader::kSimTurfStorageCreator | 0x40u;
            const uint32_t enc_reader = Shader::kSimTurfStorageBit | (pool ? Shader::kSimTurfStoragePool : 0u) | 0x40u;
            const uint64_t addr = pool ? 0x20000000ull : 0x10000000ull;

            // Allocation failure rolls back entry and falls back to game's buffer.
            g_fail_alloc = true;
            VkDescriptorBufferInfo bf = sim_turf_private_binding(addr, enc_creator, salign);
            CHECK(bf.buffer == VK_NULL_HANDLE);
            CHECK(sim_turf_private[pool].empty());
            CHECK(sim_turf_bound().empty());

            // Normal allocation creates stock-sized private buffer immediately and keeps it bound.
            g_fail_alloc = false;
            g_alloc_calls = 0;
            VkDescriptorBufferInfo b0 = sim_turf_private_binding(addr, enc_creator, salign);
            CHECK(b0.buffer != VK_NULL_HANDLE);
            CHECK(g_alloc_calls == 1);
            CHECK(sim_turf_bound().size() == 1);
            CHECK(sim_turf_bound()[0].capacity == stock);

            VkDescriptorBufferInfo r0 = sim_turf_private_binding(addr, enc_reader, salign);
            CHECK(r0.buffer == b0.buffer);

            // Repeated creator call keeps the same stock-sized private buffer without reallocating.
            sim_turf_bound().clear();
            g_frame = 10;
            VkDescriptorBufferInfo b1 = sim_turf_private_binding(addr, enc_creator, salign);
            CHECK(b1.buffer == b0.buffer);
            CHECK(g_alloc_calls == 1);
            CHECK(sim_turf_bound().size() == 1);
            CHECK(sim_turf_bound()[0].capacity == stock);
        }
        std::puts("PASS: RX_VK_SIM_TURF_ADAPTIVE=0 keeps stock-sized private simulated-turf buffers");
        return 0;
    }

    for (const bool pool : {false, true}) {
        sim_turf_private[pool].clear();
        sim_turf_retired.clear();
        sim_turf_bound().clear();
        g_alloc_calls = 0;
        g_destroy_calls = 0;
        g_frame = 0;

        const uint32_t stock = pool ? Shader::Optimization::kSimTurfPoolCap : Shader::Optimization::kSimTurfBladeCap;
        const uint32_t enc_creator = Shader::kSimTurfStorageBit | (pool ? Shader::kSimTurfStoragePool : 0u) |
                                     Shader::kSimTurfStorageCreator | 0x40u;
        const uint32_t enc_reader = Shader::kSimTurfStorageBit | (pool ? Shader::kSimTurfStoragePool : 0u) | 0x40u;
        const uint64_t addr = pool ? 0x20000000ull : 0x10000000ull;

        // 1. Stock capacity: creator & reader stay on game's own buffer (0 allocations, 0 mirror copies).
        VkDescriptorBufferInfo b0 = sim_turf_private_binding(addr, enc_creator, salign);
        CHECK(b0.buffer == VK_NULL_HANDLE);
        CHECK(g_alloc_calls == 0);
        CHECK(sim_turf_bound().empty());

        VkDescriptorBufferInfo r0 = sim_turf_private_binding(addr, enc_reader, salign);
        CHECK(r0.buffer == VK_NULL_HANDLE);
        CHECK(g_alloc_calls == 0);

        // Normal Hyrule Field demand (well below 7/8 stock): still 0 allocations.
        g_frame = 10;
        sim_turf_observe(addr, pool, pool ? 10069u : 17013u, g_frame);
        VkDescriptorBufferInfo b1 = sim_turf_private_binding(addr, enc_creator, salign);
        CHECK(b1.buffer == VK_NULL_HANDLE);
        CHECK(g_alloc_calls == 0);
        CHECK(sim_turf_bound().empty());

        // 2. Dense turf pressure (>= 7/8 stock): promotes to a private buffer.
        g_frame = 20;
        sim_turf_observe(addr, pool, stock, g_frame);
        VkDescriptorBufferInfo b2 = sim_turf_private_binding(addr, enc_creator, salign);
        CHECK(b2.buffer != VK_NULL_HANDLE);
        CHECK(g_alloc_calls == 1);
        CHECK(sim_turf_bound().size() == 1);
        CHECK(sim_turf_bound()[0].capacity > stock);

        VkDescriptorBufferInfo r2 = sim_turf_private_binding(addr, enc_reader, salign);
        CHECK(r2.buffer == b2.buffer);

        // 3. Quiet window (600 frames of 0 demand): shrinks back to stock and retires private buffer.
        sim_turf_bound().clear();
        for (uint64_t f = 21; f <= 625; f++) {
            g_frame = f;
            sim_turf_observe(addr, pool, 0u, f);
        }
        VkDescriptorBufferInfo b3 = sim_turf_private_binding(addr, enc_creator, salign);
        CHECK(b3.buffer == VK_NULL_HANDLE);
        CHECK(g_alloc_calls == 1);
        CHECK(sim_turf_bound().empty());
        CHECK(sim_turf_retired.size() == 1);

        // Once timeline passes retirement, the retired buffer is destroyed.
        g_timeline = g_retire + 1;
        g_frame = 626;
        VkDescriptorBufferInfo r3 = sim_turf_private_binding(addr, enc_reader, salign);
        CHECK(r3.buffer == VK_NULL_HANDLE);
        CHECK(g_destroy_calls == 1);
    }

    std::puts("PASS: simulated-turf stays on game buffer at stock, promotes under pressure, and retires back to stock");
}
"""


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or "g++")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    draw = (args.source / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")

    # Verify sim_turf_sample_demand narrows post-copy barrier when mirrors.empty() while keeping COPY -> COMPUTE WAR.
    sample_fn = block(draw, "void sim_turf_sample_demand(")
    if (
        "if (mirrors.empty())" not in sample_fn
        or "VK_PIPELINE_STAGE_2_HOST_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT" not in sample_fn
        or "barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;" not in sample_fn
    ):
        raise SystemExit(
            "FAIL: sim_turf_sample_demand does not narrow post-copy barrier to HOST_BIT | COMPUTE_SHADER_BIT (HOST_READ_BIT only) when mirrors.empty()"
        )

    # Verify stock-passthrough fallback is guarded against RX_VK_SSBO_STRETCH and RX_VK_SSBO_WIDE.
    if "if (stretch && !d.is_written && addr && d.count == 1 && !Shader::IsSimTurfStorage(d))" not in draw:
        raise SystemExit("FAIL: RX_VK_SSBO_STRETCH is not guarded against IsSimTurfStorage")
    if "if (wide && d.count == 1 && addr && !Shader::IsSimTurfStorage(d))" not in draw:
        raise SystemExit("FAIL: RX_VK_SSBO_WIDE is not guarded against IsSimTurfStorage")

    start = draw.index("struct SimTurfPrivate {")
    end = draw.index("/// (RX_VK_DRAW_STATS_PROGS)")
    section = draw[start:end]

    with tempfile.TemporaryDirectory(prefix="sim-turf-passthrough-") as folder:
        src = Path(folder) / "sim_turf_passthrough.cpp"
        src.write_text(HARNESS.replace("@SIM_TURF_SECTION@", section), encoding="utf-8")
        exe = Path(folder) / "sim_turf_passthrough.exe"
        subprocess.run([args.cxx, "-std=c++20", "-I" + str(args.source / "gpu" / "vk"), str(src), "-o", str(exe)], check=True)
        for adaptive in ("1", "0"):
            env = os.environ.copy()
            env["PATH"] = str(Path(args.cxx).resolve().parent) + os.pathsep + env.get("PATH", "")
            env["RX_VK_SIM_TURF_ADAPTIVE"] = adaptive
            subprocess.run([str(exe)], check=True, env=env)


if __name__ == "__main__":
    main()
