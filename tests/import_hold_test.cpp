#include "import_hold.h"
#include <cstdio>

static int fail(int n) {
    std::fprintf(stderr, "import hold check %d failed\n", n);
    return n;
}

// (macOS) ImportRefusals: run #29's storm. A 16 MiB chunk the kernel refused (VK_ERROR_OUT_OF_DEVICE_MEMORY at
// vkAllocateMemory) asked by 1,640 draws a frame for 600 frames must reach the driver once, be counted once a frame, and
// be asked again only after its backing changes (or, for lack of memory, after an import is given back).
static int refusals() {
    constexpr int32_t kOutOfDeviceMemory = -2, kMemoryMapFailed = -5;
    constexpr uint64_t lo = 0x7fbd000000ull, hi = 0x7fbe000000ull;
    mkwvk::ImportRefusals r;
    if (!r.allow(lo, hi, 7, 3, 1)) return fail(20);   // (never refused: asked)
    r.refuse(lo, hi, 7, 3, kOutOfDeviceMemory, "vkAllocateMemory over the host pages");
    int asked = 0;
    for (uint64_t frame = 2; frame < 602; frame++)
        for (int draw = 0; draw < 1640; draw++) asked += r.allow(lo, hi, 7, 3, frame);
    if (asked != 0) return fail(21);   // (none reached the driver: the backing and the given-back count are unchanged)
    if (r.held != 600 * 1640 || r.held_frames != 600) return fail(22);   // (counted once a frame)
    if (r.rows.size() != 1 || r.rows.begin()->second.step[0] != 'v' || r.rows.begin()->second.result != kOutOfDeviceMemory)
        return fail(23);   // (remembered with its reason)
    if (!r.allow(lo, hi, 8, 3, 602) || r.retried != 1 || !r.rows.empty()) return fail(24);   // (backing changed: asked again)
    r.refuse(lo, hi, 8, 3, kOutOfDeviceMemory, "vkAllocateMemory over the host pages");
    if (r.allow(lo, hi, 8, 3, 603)) return fail(25);
    if (!r.allow(lo, hi, 8, 4, 603)) return fail(26);   // (lack of memory: an import given back since: asked again)
    // A refusal not for lack of memory (the host's pin, a geometry) waits for its backing only, not for memory given back
    r.refuse(lo, hi, 8, 4, kMemoryMapFailed, "the host's pin");
    if (r.allow(lo, hi, 8, 5, 604) || r.allow(lo, hi, 8, 9, 605)) return fail(27);
    if (!r.allow(lo, hi, 9, 9, 605)) return fail(28);
    // Ranges are exact: a neighbour, or the same start with another end, is its own question
    r.refuse(lo, hi, 9, 9, kOutOfDeviceMemory, "vkAllocateMemory over the host pages");
    if (!r.allow(lo, hi + 0x1000000, 9, 9, 606) || !r.allow(hi, hi + 0x1000000, 9, 9, 606)) return fail(29);
    // No cap: every refused range is remembered until its backing changes
    mkwvk::ImportRefusals many;
    for (uint64_t i = 0; i < 4096; i++) many.refuse(i << 24, (i + 1) << 24, 1, 0, kOutOfDeviceMemory, "x");
    for (uint64_t i = 0; i < 4096; i++)
        if (many.allow(i << 24, (i + 1) << 24, 1, 0, 1)) return fail(30);
    if (many.rows.size() != 4096 || many.held_frames != 4096) return fail(31);
    return 0;
}

int main() {
    mkwvk::ImportHolds h;
    if (!h.allow(1, 2, 0)) return fail(1);
    h.deny_for(1, 2, 0);
    if (h.allow(1, 2, mkwvk::ImportHolds::kGapMs - 1)) return fail(2);
    if (!h.allow(1, 2, mkwvk::ImportHolds::kGapMs)) return fail(3);
    if (!h.allow(3, 4, 100)) return fail(4);
    h.deny_for(1, 2, 5000);
    if (h.allow(1, 2, 5000 + mkwvk::ImportHolds::kGapMs - 1)) return fail(5);

    mkwvk::ImportHolds capped;
    for (uint64_t i = 0; i < mkwvk::ImportHolds::kMax + 6; i++) capped.deny_for(i, i + 1, 0);
    if (capped.rows.size() != mkwvk::ImportHolds::kMax) return fail(6);
    if (!capped.allow(0, 1, 0)) return fail(7);
    const uint64_t newest = mkwvk::ImportHolds::kMax + 5;
    if (capped.allow(newest, newest + 1, 0)) return fail(8);
    return refusals();
}
