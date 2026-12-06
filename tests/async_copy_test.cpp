// gpu/vk/async_copy.h's rules for RX_VK_ASYNC_IMPORT's copy (tests/test_async_copy.py): which ranges the copy refuses, and which
// bindings take a copy made before. No Vulkan, no guest memory.
#include "async_copy.h"

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) ((c) ? (void)0 : (void)(std::printf("FAIL line %d: %s\n", __LINE__, #c), failures++))

struct Ref {
    uint64_t buffer = 0, offset = 0;
};
}  // namespace

int main() {
    // (late: a page whose write-back the GPU has not finished, or a late capture copy; the pages asked are the range's own)
    uint64_t asked_first = 0, asked_last = 0;
    uint64_t wb = 0;
    std::vector<uint64_t> held;
    std::vector<uint64_t> looked;
    const auto wb_max = [&](uint64_t first, uint64_t last) { return asked_first = first, asked_last = last, wb; };
    const auto is_held = [&](uint64_t page) {
        looked.push_back(page);
        for (uint64_t h : held)
            if (h == page) return true;
        return false;
    };
    CHECK(!async_copy::late(0x10000, 256, 100, wb_max, is_held));
    CHECK(asked_first == 0x10 && asked_last == 0x10 && looked.size() == 1 && looked[0] == 0x10);
    // (a range across a page's end: both pages)
    looked.clear();
    CHECK(!async_copy::late(0x10FFF, 2, 100, wb_max, is_held));
    CHECK(asked_first == 0x10 && asked_last == 0x11 && looked.size() == 2);
    // (4 MB from a page's start: 1024 pages, the last one 0x10 + 1023)
    looked.clear();
    CHECK(!async_copy::late(0x10000, 4ull << 20, 100, wb_max, is_held));
    CHECK(asked_last == 0x10 + 1023 && looked.size() == 1024);
    // (the GPU's progress: a write-back at it is done, one past it is not)
    wb = 100;
    CHECK(!async_copy::late(0x10000, 4096, 100, wb_max, is_held));
    wb = 101;
    CHECK(async_copy::late(0x10000, 4096, 100, wb_max, is_held));
    wb = 0;
    // (a late capture copy in the middle of the range)
    held = {0x12};
    CHECK(async_copy::late(0x10000, 3 * 4096, 100, wb_max, is_held));
    CHECK(!async_copy::late(0x10000, 2 * 4096, 100, wb_max, is_held));
    held.clear();
    // (nothing to read: not late; a range past the address space's end: refused, the safe side. No page asked of either)
    looked.clear(), asked_first = asked_last = 7;
    CHECK(!async_copy::late(0x10000, 0, 100, wb_max, is_held));
    CHECK(async_copy::late(UINT64_MAX - 10, 4096, 100, wb_max, is_held));
    CHECK(looked.empty() && asked_first == 7 && asked_last == 7);

    // (the memo: the same range in the same recording, as of the same capture, takes the copy; anything else does not)
    async_copy::Memo<Ref> memo;
    CHECK(!memo.find(0x10000, 256, 1, 5));
    memo.put(0x10000, 256, 1, 5, Ref{11, 512});
    const Ref* r = memo.find(0x10000, 256, 1, 5);
    CHECK(r && r->buffer == 11 && r->offset == 512);
    CHECK(!memo.find(0x10000, 256, 2, 5));    // (the next recording: its stream is another)
    CHECK(!memo.find(0x10000, 256, 1, 6));    // (a capture taken since: the bytes as submitted are others)
    CHECK(!memo.find(0x10000, 512, 1, 5));    // (another size)
    CHECK(!memo.find(0x10100, 256, 1, 5));    // (another start)
    // (no recording: never a copy, even one put with 0)
    memo.put(0x20000, 64, 0, 5, Ref{12, 0});
    CHECK(!memo.find(0x20000, 64, 0, 5));
    // (two ranges in one slot: the later one's copy, the earlier one copied again)
    uint64_t other = 0x10000 + 256;
    while (async_copy::Memo<Ref>::slot_of(other, 256) != async_copy::Memo<Ref>::slot_of(0x10000, 256)) other += 256;
    memo.put(other, 256, 1, 5, Ref{13, 0});
    CHECK(!memo.find(0x10000, 256, 1, 5));
    CHECK(memo.find(other, 256, 1, 5) && memo.find(other, 256, 1, 5)->buffer == 13);
    // (ranges a page apart spread over the slots, not into a few)
    std::vector<int> used(64, 0);
    for (uint64_t g = 0; g < 64 * 4096; g += 4096) used[async_copy::Memo<Ref>::slot_of(0x40000000 + g, 4096)]++;
    int empty = 0;
    for (int u : used) empty += u == 0;
    CHECK(empty < 32);

    if (failures) return 1;
    std::printf("ok: async_copy.h: late ranges refused, copies taken again only in their recording and capture\n");
    return 0;
}
