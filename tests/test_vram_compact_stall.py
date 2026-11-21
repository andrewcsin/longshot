"""A slow VMA pass closes the sweep without leaving pending moves or losing completed copies."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

ROOT = Path(__file__).resolve().parent.parent
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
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
VkResult begin_result = VK_INCOMPLETE;
uint64_t reclaimed = 0;
uint32_t reclaimed_blocks = 0;
std::chrono::milliseconds elapsed{0}, begin_time{0}, end_time{0};
[[maybe_unused]] std::chrono::steady_clock::time_point compact_now() {
    return std::chrono::steady_clock::time_point(elapsed);
}
Move candidates[] = {{10, copy}, {20, copy}};
void fixture_logf(const char*, ...) {}
#define logf fixture_logf

VkResult vmaBeginDefragmentation(int, const VmaDefragmentationInfo*, VmaDefragmentationContext* ctx) {
    *ctx = 1;
    reclaimed = reclaimed_blocks = 0;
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
    if (!expect_copies) return VK_SUCCESS;
    reclaimed += 240;
    reclaimed_blocks += 3;
    return VK_INCOMPLETE;
}
void vmaEndDefragmentation(int, int ctx, VmaDefragmentationStats* stats) {
    assert(ctx && !opened);
    ++sweeps_ended;
    *stats = {reclaimed, reclaimed_blocks};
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
    auto result = OPEN_PASS(moves, &bytes, &blocks);
    assert(!image_compact_active() && "a slow begin kept the sweep running");
    CHECK_STALLED(result);
    assert(moves.empty() && !opened && bytes == 0 && blocks == 0);
    assert(passes_begun == 1 && passes_ended == 1 && sweeps_ended == 1);

    assert(image_compact_begin(1024, 12));
    begin_result = VK_SUCCESS;
    result = OPEN_PASS(moves, nullptr, nullptr);
    CHECK_STALLED(result);
    assert(moves.empty() && !opened && !image_compact_active());
    assert(passes_begun == 2 && passes_ended == 1 && sweeps_ended == 2);

    assert(image_compact_begin(1024, 12));
    begin_result = VK_INCOMPLETE;
    begin_time = 49ms;
    expect_copies = true;
    CHECK_MORE(OPEN_PASS(moves, nullptr, nullptr));
    assert(opened && moves.size() == 2 && moves[0].src == 10 && moves[1].src == 20);
    end_time = 49ms;
    CHECK_MORE(image_compact_pass_end(nullptr, nullptr));
    assert(image_compact_active() && !opened);

    CHECK_MORE(OPEN_PASS(moves, nullptr, nullptr));
    end_time = 51ms;
    bytes = blocks = 0;
    result = image_compact_pass_end(&bytes, &blocks);
    assert(!image_compact_active() && "a slow end kept the sweep running");
    CHECK_STALLED(result);
    assert(!opened && bytes == 480 && blocks == 6);
    assert(passes_begun == 4 && passes_ended == 3 && sweeps_ended == 3);

    assert(image_compact_begin(1024, 12));
    CHECK_MORE(OPEN_PASS(moves, nullptr, nullptr));
    end_time = 1ms;
    CHECK_MORE(image_compact_pass_end(nullptr, nullptr));
    begin_time = 50ms;
    expect_copies = false;
    result = OPEN_PASS(moves, &bytes, &blocks);
    CHECK_STALLED(result);
    assert(moves.empty() && !opened && !image_compact_active());
    assert(bytes == 240 && blocks == 3);
    assert(passes_begun == 6 && passes_ended == 5 && sweeps_ended == 4);
    CHECK_COOLDOWN();
}
"""

COOLDOWN = r"""
#include "vram_compact.h"

using VkImage = int;
using VkImageView = int;
uint64_t frame_no = 123;
unsigned reaper_checks = 0;
bool vram_usage(uint64_t* used, uint64_t* allowed) { *used = 0; *allowed = 1ull << 30; return true; }
bool textures_pool_usage(uint64_t* blocks, uint64_t* free, uint64_t* kept) {
    *blocks = 1ull << 30; *free = 512ull << 20; *kept = 0;
    return true;
}
size_t images_to_reap() { ++reaper_checks; return 0; }
/* SCHEDULE */

void check_cooldown(std::vector<ImageMove>& moves) {
    using namespace std::chrono_literals;
    // Pressure can make the next check due while the earlier stall's cooldown still applies.
    compact.next_check = frame_no;
    const auto checks = reaper_checks;
    const auto begins = passes_begun;
    elapsed += 4999ms;
    assert(!compact_next_pass(moves));
    assert(reaper_checks == checks && passes_begun == begins);
    elapsed += 1ms;
    begin_time = 1ms;
    begin_result = VK_SUCCESS;
    assert(!compact_next_pass(moves));
    assert(reaper_checks == checks + 1 && passes_begun == begins + 1);
    assert(!image_compact_active());
    begin_result = VK_INCOMPLETE;
}

void check_schedule() {
    using namespace std::chrono_literals;
    std::vector<ImageMove> moves;
    compact.next_check = frame_no + 1;
    assert(!compact_next_pass(moves) && reaper_checks == 0);

    compact.next_check = frame_no;
    begin_time = 50ms;
    expect_copies = false;
    assert(!compact_next_pass(moves));
    assert(moves.empty() && !image_compact_active() && compact.all_freed == 0);
    check_cooldown(moves);

    compact = {};
    compact.pressed = true;
    begin_time = 1ms;
    end_time = 51ms;
    expect_copies = true;
    assert(compact_next_pass(moves) && moves.size() == 2);
    compact_end_pass();
    assert(!image_compact_active() && compact.all_freed == 240);
    check_cooldown(moves);

    compact = {};
    compact.pressed = true;
    begin_time = 50ms;
    end_time = 1ms;
    assert(compact_next_pass(moves) && moves.size() == 2);
    compact_end_pass();
    assert(!image_compact_active() && compact.all_freed == 240);
    check_cooldown(moves);
}
#define CHECK_COOLDOWN() check_schedule()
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
        fixture += "#define OPEN_PASS(...) image_compact_pass(__VA_ARGS__, false)\n"
        tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
        schedule = block(tex, "struct Compact {") + " compact;\n"
        schedule += "\n".join(block(tex, marker) for marker in
                              ("void compact_finish(", "void compact_end_pass(", "bool compact_next_pass("))
        scheduling_fixture = COOLDOWN.replace("/* SCHEDULE */", schedule.replace("std::chrono::steady_clock::now()", "compact_now()"))
    else:
        # Run the same VMA calls against the pre-fix implementation to expose the stall.
        fixture = "#define CHECK_STALLED(result) assert(!(result))\n#define CHECK_MORE(result) assert(result)\n"
        fixture += "#define OPEN_PASS(...) image_compact_pass(__VA_ARGS__)\n"
        scheduling_fixture = "#define CHECK_COOLDOWN() (void)0\n"
    with tempfile.TemporaryDirectory(prefix="vram-compact-stall-") as tmp:
        cpp = Path(tmp) / "compact-stall.cpp"
        exe = Path(tmp) / "compact-stall.exe"
        cpp.write_text("\n".join((STUBS, fixture, state, *functions, scheduling_fixture, CASES)), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu/vk"),
                        str(cpp), "-o", str(exe)], check=True)
        env = os.environ.copy()
        env.pop("RX_VK_COMPACT_MB", None)
        subprocess.run([str(exe)], check=True, env=env)


if __name__ == "__main__":
    main()
