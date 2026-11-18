// Buffer writes invalidate sampled texture data only after their GPU timeline value completes.
#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>

namespace mkwvk {
class GpuWriteHistory {
    struct Span {
        uint64_t end, value;
    };
    // Writes in a submission share a timeline value. Merge touching ranges before
    // publishing them so a later, unfinished write cannot hide a finished write.
    using Ranges = std::map<uint64_t, uint64_t>;
    std::map<uint64_t, Ranges> pending;
    std::map<uint64_t, Span> finished;

    void publish(uint64_t lo, uint64_t hi, uint64_t value) {
        auto it = finished.lower_bound(lo);
        if (it != finished.begin()) {
            auto prev = std::prev(it);
            if (prev->second.end > lo) {
                const Span old = prev->second;
                prev->second.end = lo;
                if (old.end > hi) finished.emplace_hint(it, hi, old);
            }
            if (prev->second.end == lo && prev->second.value == value) {
                lo = prev->first;
                finished.erase(prev);
            }
        }
        while (it != finished.end() && it->first < hi) {
            const Span old = it->second;
            it = finished.erase(it);
            if (old.end > hi) {
                it = finished.emplace_hint(it, hi, old);
                break;
            }
        }
        if (it != finished.end() && it->first == hi && it->second.value == value) {
            hi = it->second.end;
            it = finished.erase(it);
        }
        finished.emplace_hint(it, lo, Span{hi, value});
    }

public:
    void record(uint64_t lo, uint64_t hi, uint64_t value) {
        if (lo >= hi) return;
        auto& ranges = pending[value];
        auto next = ranges.upper_bound(lo);
        if (next != ranges.begin()) {
            auto prev = std::prev(next);
            if (prev->second >= hi) return;
            if (prev->second >= lo) {
                lo = prev->first;
                ranges.erase(prev);
            }
        }
        while (next != ranges.end() && next->first <= hi) {
            hi = std::max(hi, next->second);
            next = ranges.erase(next);
        }
        ranges.emplace_hint(next, lo, hi);
    }

    void complete(uint64_t value) {
        auto batch = pending.begin();
        while (batch != pending.end() && batch->first <= value) {
            for (auto [lo, hi] : batch->second) publish(lo, hi, batch->first);
            batch = pending.erase(batch);
        }
        // Preserve the renderer's bound on retained completed write ranges.
        while (finished.size() > 65536) finished.erase(finished.begin());
    }

    uint64_t newest(uint64_t lo, uint64_t hi) const {
        if (lo >= hi) return 0;
        auto it = finished.upper_bound(lo);
        if (it != finished.begin()) --it;
        uint64_t newest = 0;
        for (; it != finished.end() && it->first < hi; ++it)
            if (lo < it->second.end) newest = std::max(newest, it->second.value);
        return newest;
    }
};
}  // namespace mkwvk
