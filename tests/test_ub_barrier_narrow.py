"""Narrowed transfer barriers in ub_batch_emit() and flush_ub_updates() (gpu/vk/vk_replay.cpp).

Verifies that flush_ub_updates() / ub_batch_emit() use stage-narrowed VkMemoryBarrier2 barriers
instead of full ALL_COMMANDS -> ALL_COMMANDS drains:
1. First batch: ALL_COMMANDS (MEMORY_WRITE) -> TRANSFER (TRANSFER_WRITE).
2. Consecutive overlapping / cross-buffer batches: TRANSFER (TRANSFER_WRITE) -> TRANSFER (TRANSFER_WRITE).
3. Post-flush visibility barrier: full_barrier(cmd) so immediately following recording-end
   full_barrier(cmd) / transfer_barrier(cmd) dedupes cleanly (0 extra barriers).
4. CPU-only flush (no GPU import): 0 barriers emitted.

No GPU or game. Run with: python -I -B tests/test_ub_barrier_narrow.py --headers <Vulkan headers> [--cxx g++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <utility>
#include <vector>

namespace mkwvk {
@@BUFFERREF@@;
const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)7;
constexpr uint64_t kPool = 0x40000, kBase[2] = {0x100000, 0x200000};
VkBuffer pool_buffer(int i) { return (VkBuffer)(uintptr_t)(0x100 + i); }
BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t n, bool) {
    for (int i = 0; i < 2; i++)
        if (gpu >= kBase[i] && gpu - kBase[i] < kPool && n <= kPool - (gpu - kBase[i]))
            return {pool_buffer(i), gpu - kBase[i], n, 0};
    return {};
}
uint64_t gpu_pool_piece(uint64_t gpu, uint64_t n, bool& in_pool) {
    in_pool = false;
    for (int i = 0; i < 2; i++)
        if (gpu >= kBase[i] && gpu - kBase[i] < kPool)
            return in_pool = true, std::min<uint64_t>(n, kPool - (gpu - kBase[i]));
    return n;
}
uint64_t stream_used = 0;
BufferRef stream_copy(const void*, uint64_t n) {
    const uint64_t at = (stream_used + 255) & ~255ull;
    stream_used = at + n;
    return {(VkBuffer)(uintptr_t)0x900, at, n, 0};
}
int guest_cpu_write(uint64_t, const void*, uint64_t) { return 1; }

struct BarrierRec {
    VkPipelineStageFlags2 src_stage, dst_stage;
    VkAccessFlags2 src_access, dst_access;
};
std::vector<BarrierRec> recorded_barriers;
unsigned recorded_copies = 0;
}

namespace mkwvk::rec {
void rx_vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo* d) {
    for (uint32_t i = 0; i < d->memoryBarrierCount; i++) {
        const auto& b = d->pMemoryBarriers[i];
        recorded_barriers.push_back({b.srcStageMask, b.dstStageMask, b.srcAccessMask, b.dstAccessMask});
    }
}
void rx_vkCmdUpdateBuffer(VkCommandBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, const void*) {}
void rx_vkCmdCopyBuffer(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) { ++recorded_copies; }
}

namespace mkwvk {
std::atomic<int64_t> st_barriers_left_out{0}, st_barriers_made{0};
VkCommandBuffer last_barrier_cmd{};
uint64_t last_barrier_epoch = 0;
bool env_on(const char*) { return false; }
struct GprofSpan { int items = 0; uint64_t bytes = 0; GprofSpan(VkCommandBuffer, const char*) {} };
constexpr uint32_t kRbWriterUb = 0x10000;
void memory_writer_note(uint32_t, uint64_t) {}
@@UBUPDATE@@
std::deque<UbUpdate> ub_updates;
size_t ub_first_of_recording = 0;
@@WORK_STATE@@
}
@@WRAPPERS@@
namespace mkwvk {
@@FULL_BARRIER_DECL@@
@@FULL_BARRIER@@
@@PARTS@@

int problems = 0;
void check(bool cond, const char* msg) {
    if (!cond) {
        ++problems;
        std::printf("FAIL: %s\n", msg);
    }
}

void reset() {
    recorded_barriers.clear();
    recorded_copies = 0;
    ub_updates.clear();
    ub_first_of_recording = 0;
    stream_used = 0;
    last_barrier_cmd = VK_NULL_HANDLE;
}

void add_upd(uint64_t addr, uint64_t n) {
    ub_updates.push_back({1, addr, std::vector<uint8_t>(n, 0x5A)});
}

int main() {
    // 1. Multi-batch overlapping flush: 3 batches -> 4 barriers:
    //    [0] ALL_COMMANDS (MEMORY_WRITE) -> TRANSFER (TRANSFER_WRITE)
    //    [1] TRANSFER (TRANSFER_WRITE) -> TRANSFER (TRANSFER_WRITE)
    //    [2] TRANSFER (TRANSFER_WRITE) -> TRANSFER (TRANSFER_WRITE)
    //    [3] full_barrier (ALL_COMMANDS -> ALL_COMMANDS), deduping a trailing full_barrier(cb)
    reset();
    add_upd(kBase[0] + 0x100, 64);
    add_upd(kBase[0] + 0x100, 64);
    add_upd(kBase[1] + 0x100, 64);
    flush_ub_updates(cb);
    check(recorded_copies == 3, "expected 3 batches");
    check(recorded_barriers.size() == 4, "expected 4 barriers for 3 batches");
    if (recorded_barriers.size() == 4) {
        const auto& b0 = recorded_barriers[0];
        check(b0.src_stage == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT &&
              b0.src_access == VK_ACCESS_2_MEMORY_WRITE_BIT &&
              b0.dst_stage == VK_PIPELINE_STAGE_2_TRANSFER_BIT &&
              b0.dst_access == VK_ACCESS_2_TRANSFER_WRITE_BIT,
              "first batch barrier must be ALL_COMMANDS(MEMORY_WRITE) -> TRANSFER(TRANSFER_WRITE)");
        for (size_t i = 1; i <= 2; ++i) {
            const auto& bi = recorded_barriers[i];
            check(bi.src_stage == VK_PIPELINE_STAGE_2_TRANSFER_BIT &&
                  bi.src_access == VK_ACCESS_2_TRANSFER_WRITE_BIT &&
                  bi.dst_stage == VK_PIPELINE_STAGE_2_TRANSFER_BIT &&
                  bi.dst_access == VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  "inter-batch barrier must be TRANSFER(TRANSFER_WRITE) -> TRANSFER(TRANSFER_WRITE)");
        }
        const auto& bf = recorded_barriers[3];
        check(bf.src_stage == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT &&
              bf.src_access == VK_ACCESS_2_MEMORY_WRITE_BIT &&
              bf.dst_stage == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT &&
              bf.dst_access == (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT),
              "final barrier must be full_barrier so recording-end dedupes");
    }
    full_barrier(cb);
    check(recorded_barriers.size() == 4, "trailing full_barrier(cb) after flush_ub_updates must dedupe (0 extra barriers)");

    // 2. CPU-only updates (no GPU import): 0 copies, 0 barriers.
    reset();
    add_upd(0x180000, 32);
    flush_ub_updates(cb);
    check(recorded_copies == 0 && recorded_barriers.empty(), "CPU-only flush must emit 0 barriers");

    if (problems) return 1;
    std::printf("PASS: ub_batch_emit uses narrowed transfer barriers, flush_ub_updates dedupes recording-end full_barrier, and skips CPU-only barriers\n");
    return 0;
}
}
int main() { return mkwvk::main(); }
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--headers", required=True, type=Path)
    a = p.parse_args()

    vk = ROOT / "gpu/vk"
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    work = (vk / "vk_work.h").read_text(encoding="utf-8")
    texture = (vk / "vk_texture.cpp").read_text(encoding="utf-8")
    texture_h = (vk / "vk_texture.h").read_text(encoding="utf-8")

    note = between(work, "namespace mkwvk {\nextern thread_local uint64_t work_epoch;", "} // namespace mkwvk")[len("namespace mkwvk {"):]
    note += "thread_local uint64_t work_epoch = 0;\nthread_local bool other_work_since_barrier = true;\n"
    note += ("bool gprof_glue_on() { return false; }\nGprofGlue::GprofGlue(VkCommandBuffer c, const char* l) : cmd(c), label(l) {}\n"
             "GprofGlue::~GprofGlue() {}\n")
    wrappers = "\n".join(between(work, "#define " + name + "(", "\n")
                         for name in ("MKWVK_CMD0_", "MKWVK_CMD0", "MKWVK_GLUE",
                                      "vkCmdPipelineBarrier2", "vkCmdUpdateBuffer", "vkCmdCopyBuffer"))
    parts = [block(replay, "BufferRef gpu_piece_bind(uint64_t gpu, uint64_t& n) {"),
             block(replay, "bool gpu_put(VkCommandBuffer cmd, const BufferRef& b, const uint8_t* d, uint64_t k) {"),
             block(replay, "struct UbBatch {") + ";",
             block(replay, "bool ub_batch_add(UbBatch& b, VkBuffer src, VkBuffer dst, uint64_t from, uint64_t at, uint64_t k) {")]
    if "void ub_transfer_barrier(" in replay:
        parts.append(block(replay, "void ub_transfer_barrier("))
    parts += [block(replay, "void ub_batch_emit(VkCommandBuffer cmd, UbBatch& b) {"),
              block(replay, "void flush_ub_updates(VkCommandBuffer cmd) {")]

    src = (FIXTURE
           .replace("@@BUFFERREF@@", block((vk / "vk_internal.h").read_text(encoding="utf-8"), "struct BufferRef {"))
           .replace("@@UBUPDATE@@", block(replay, "struct UbUpdate {") + ";")
           .replace("@@WORK_STATE@@", note)
           .replace("@@WRAPPERS@@", wrappers)
           .replace("@@FULL_BARRIER_DECL@@", between(texture_h, "void full_barrier(", "\n"))
           .replace("@@FULL_BARRIER@@", block(texture, "void full_barrier(VkCommandBuffer cmd, const char* why) {"))
           .replace("@@PARTS@@", "\n".join(parts)))

    with tempfile.TemporaryDirectory(prefix="ub-barrier-narrow-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        cpp.write_text(src, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-Wno-unused-parameter", "-I" + str(a.headers), str(cpp), "-o", str(exe)], check=True)
        res = subprocess.run([str(exe)], capture_output=True, text=True)
        if res.stdout:
            print(res.stdout, end="")
        if res.stderr:
            print(res.stderr, end="", file=sys.stderr)
        if res.returncode:
            raise SystemExit(res.returncode)


if __name__ == "__main__":
    main()
