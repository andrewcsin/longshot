// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot, the map-change proposal 04, after B1/B2) RX_VK_ASYNC_IMPORT's read binding next to an import: the range grown over
// the imports it overlaps, as pool_lookup's plan grows a synchronous import, and sent to the background thread too; once it is
// in (bg_drain), the imports it holds whole taken in, as pool_lookup's merge takes them in. Before, such a binding imported on
// the replay thread: a tour Hyrule Field <-> Market twice left 51 of them there, 588 ms, with the switch on. Nothing of Vulkan
// here: tests/import_grow_test.cpp.
#pragma once
#include <cstdint>
#include <vector>

namespace import_grow {

struct Import {
    uint64_t lo, hi;
    bool gpu_only;   // (Pool::gpu_only: the GPU wrote it past what is copied back, so those bytes are in its mirror alone)
    // (Pool::gpu_written: the GPU wrote it through a binding of its mirror. Copied back at the submission's end, or not at all
    // when the write-back was left out (wb_leave_out: large buffers the CPU never reads), so its mirror can be newer than guest
    // memory as gpu_only's is)
    bool gpu_written;
};

enum class Why { kGrown, kOff, kGpuOnly, kGpuWritten, kTooLarge };
struct Range {
    uint64_t lo, hi;
    Why why;
};

/// No larger than pool_lookup's merge takes in (its 1 GB)
constexpr uint64_t kMost = 1ull << 30;

/// [lo, hi), the binding's chunks, grown over every import it overlaps until none reaches past it (overlapping(lo, hi): the imports
/// that overlap [lo, hi), as a std::vector<Import>). Not grown, and the binding left to the synchronous path as before: with
/// RX_VK_ASYNC_GROW=0 (on false), over an import the GPU wrote past what is copied back or through its mirror (the copy the
/// binding is served meanwhile reads guest memory, which may not have those bytes, where the synchronous path's pool inherits
/// that mirror), or past kMost. With no import there: [lo, hi) as it is
template <class Overlapping>
Range grow(uint64_t lo, uint64_t hi, bool on, Overlapping overlapping) {
    for (bool grew = true; grew;) {
        grew = false;
        for (const Import& o : overlapping(lo, hi)) {
            if (!on) return {lo, hi, Why::kOff};
            if (o.gpu_only) return {lo, hi, Why::kGpuOnly};
            if (o.gpu_written) return {lo, hi, Why::kGpuWritten};
            if (o.lo < lo) lo = o.lo, grew = true;
            if (o.hi > hi) hi = o.hi, grew = true;
        }
    }
    if (hi - lo > kMost) return {lo, hi, Why::kTooLarge};
    return {lo, hi, Why::kGrown};
}

/// An import the background made, [lo, hi), against the imports it overlaps when it is drained: true when it holds each whole
/// (they are taken in). False, and it is dropped, the imports left as they are: one reaches past it (a chunk imported ahead that
/// an import made since covers in part, or one grown over an import that a synchronous one has grown further meanwhile), or the
/// GPU has written one since the range was sent (grow refused it then: gpu_only or gpu_written). Taken in, its mirror's
/// contents would wait for the new pool's first binding to be inherited (mirror_make), and a pool imported ahead may not be bound
/// before that wait is over (kIdleEpochs); the synchronous path takes it in at a binding, whose mirror is made at once
inline bool takes_in(uint64_t lo, uint64_t hi, const std::vector<Import>& overlapping) {
    for (const Import& o : overlapping)
        if (o.lo < lo || o.hi > hi || o.gpu_only || o.gpu_written) return false;
    return true;
}

/// Whether an import under way, [x, end), is one a lookup of [lo, hi) (chunks [want_lo, want_hi)) waits for rather than import
/// again: the range's own, a chunk of it imported ahead, or one grown that holds it (chunked: only import_in_background grows,
/// and only in chunks; by pool, the lookup finds its import by its own start after the wait, which a grown one is not)
inline bool waited_for(uint64_t x, uint64_t end, uint64_t lo, uint64_t hi, uint64_t want_lo, uint64_t want_hi, bool chunked) {
    return x == lo || (chunked && x >= want_lo && x < want_hi) || (chunked && x <= lo && end >= hi);
}

}   // namespace import_grow
