"""A slow VMA pass closes the sweep without leaving pending moves or losing completed copies."""

import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

ROOT = Path(__file__).resolve().parent.parent
STUBS = r"""
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <vector>

using VkResult = int;
constexpr VkResult VK_SUCCESS = 0, VK_INCOMPLETE = 5;
constexpr int VK_NULL_HANDLE = 0;
using VmaDefragmentationContext = int;
struct ImageMove { int src; };
enum MoveOperation { copy, VMA_DEFRAGMENTATION_MOVE_OPERATION_IGNORE };
struct Move { int srcAllocation; MoveOperation operation; };
struct VmaDefragmentationPassMoveInfo { uint32_t moveCount; Move* pMoves; };
struct VmaDefragmentationStats { uint64_t bytesFreed; uint32_t deviceMemoryBlocksFreed; };
struct VmaDefragmentationInfo { int pool; uint64_t maxBytesPerPass; uint32_t maxAllocationsPerPass; };

int vma = 1, texture_pool = 1;
bool opened = false, expect_copies = true;
int passes_begun = 0, passes_ended = 0, sweeps_ended = 0;
VkResult begin_result = VK_INCOMPLETE, end_result = VK_INCOMPLETE;
std::chrono::milliseconds elapsed{0}, begin_time{0}, end_time{0};
[[maybe_unused]] std::chrono::steady_clock::time_point compact_now() {
    return std::chrono::steady_clock::time_point(elapsed);
}
Move candidates[] = {{10, copy}, {20, copy}};

VkResult vmaBeginDefragmentation(int, const VmaDefragmentationInfo*, VmaDefragmentationContext* ctx) {
    *ctx = 1;
    return VK_SUCCESS;
}
VkResult vmaBeginDefragmentationPass(int, int ctx, VmaDefragmentationPassMoveInfo* pass) {
    assert(ctx && !opened);
    ++passes_begun;
    elapsed += begin_time;
    if (begin_result == VK_INCOMPLETE) {
        opened = true;
        for (auto& candidate : candidates) candidate.operation = copy;
        *pass = {2, candidates};
    }
    return begin_result;
}
VkResult vmaEndDefragmentationPass(int, int ctx, VmaDefragmentationPassMoveInfo* pass) {
    assert(ctx && opened && pass->moveCount == 2);
    for (const auto& candidate : candidates)
        assert(candidate.operation == (expect_copies ? copy : VMA_DEFRAGMENTATION_MOVE_OPERATION_IGNORE));
    opened = false;
    ++passes_ended;
    elapsed += end_time;
    return end_result;
}
void vmaEndDefragmentation(int, int ctx, VmaDefragmentationStats* stats) {
    assert(ctx && !opened);
    ++sweeps_ended;
    *stats = {240, 3};
}
"""

CASES = r"""
int main() {
    using namespace std::chrono_literals;
    std::vector<ImageMove> moves{{-1}};
    uint64_t bytes = 0;
    uint32_t blocks = 0;

    begin_time = 50ms;
    expect_copies = false;
    assert(image_compact_begin(1024, 12));
    auto result = image_compact_pass(moves, &bytes, &blocks);
    assert(!image_compact_active() && "a slow begin kept the sweep running");
    CHECK_STALLED(result);
    assert(moves.empty() && !opened && bytes == 240 && blocks == 3);
    assert(passes_begun == 1 && passes_ended == 1 && sweeps_ended == 1);

    assert(image_compact_begin(1024, 12));
    begin_result = VK_SUCCESS;
    result = image_compact_pass(moves, nullptr, nullptr);
    CHECK_STALLED(result);
    assert(moves.empty() && !opened && !image_compact_active());
    assert(passes_begun == 2 && passes_ended == 1 && sweeps_ended == 2);

    assert(image_compact_begin(1024, 12));
    begin_result = VK_INCOMPLETE;
    begin_time = 49ms;
    expect_copies = true;
    CHECK_MORE(image_compact_pass(moves, nullptr, nullptr));
    assert(opened && moves.size() == 2 && moves[0].src == 10 && moves[1].src == 20);
    end_time = 49ms;
    CHECK_MORE(image_compact_pass_end(nullptr, nullptr));
    assert(image_compact_active() && !opened);

    CHECK_MORE(image_compact_pass(moves, nullptr, nullptr));
    end_time = 51ms;
    bytes = blocks = 0;
    result = image_compact_pass_end(&bytes, &blocks);
    assert(!image_compact_active() && "a slow end kept the sweep running");
    CHECK_STALLED(result);
    assert(!opened && bytes == 240 && blocks == 3);
    assert(passes_begun == 4 && passes_ended == 3 && sweeps_ended == 3);
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    source = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    first = source.index("VmaDefragmentationContext compact_ctx =")
    last = source.index("bool image_compact_begin(")
    state = source[first:last].strip().removesuffix("}").strip()
    state = re.sub(r"^auto compact_now[^\n]*\n", "", state, flags=re.M)
    functions = []
    for name in ("image_compact_begin", "image_compact_active", "image_compact_pass", "image_compact_pass_end"):
        marker = re.search(rf"^\w+ {name}\(", source, re.M)
        assert marker, name
        functions.append(block(source, marker.group(0), where="gpu/vk/vk_vma.cpp"))
    header = (ROOT / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    if "enum class ImageCompactResult" in header:
        fixture = block(header, "enum class ImageCompactResult", where="gpu/vk/vk_internal.h") + ";\n"
        fixture += "#define CHECK_STALLED(result) assert((result) == ImageCompactResult::stalled)\n"
        fixture += "#define CHECK_MORE(result) assert((result) == ImageCompactResult::more)\n"
    else:
        # Run the same VMA calls against the pre-fix implementation to expose the stall.
        fixture = "#define CHECK_STALLED(result) assert(!(result))\n#define CHECK_MORE(result) assert(result)\n"
    with tempfile.TemporaryDirectory(prefix="vram-compact-stall-") as tmp:
        cpp = Path(tmp) / "compact-stall.cpp"
        exe = Path(tmp) / "compact-stall.exe"
        cpp.write_text("\n".join((STUBS, fixture, state, *functions, CASES)), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
