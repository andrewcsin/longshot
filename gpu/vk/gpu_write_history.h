// Buffer writes invalidate sampled texture data only after their GPU timeline value completes.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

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
    static constexpr std::size_t max_ranges = 65536;
    std::size_t pending_ranges = 0;
    // Under pressure an untracked write can dirty any previously written region.
    // Keep both timeline ends: a newer unfinished write cannot hide an older
    // completed write, and an unfinished stamp must never be returned to a reader.
    uint64_t overflow_first = UINT64_MAX, overflow_last = 0;
    uint64_t finished_floor = 0, completed = 0;

    // A drawn image may own the only copy of its pixels. Only an actual buffer
    // write to its bytes, ordered after the draw, can replace them. Register live
    // images at creation. (segment: 0 since one thread replays every command buffer.)
    // A first successful replacement transfers ownership back to guest memory.
    using Position = std::tuple<uint64_t, uint64_t, uint64_t>;  // timeline, segment, order within segment
    struct Image {
        uint64_t end = 0, first_write = 0;
        Position draw{}, write{};
        // Exact ranges after the draw, kept by submission until taken.
        std::map<uint64_t, std::vector<std::pair<uint64_t, uint64_t>>> wr;
    };
    using ImageKey = std::pair<uint64_t, uint32_t>;  // storage start, live texture id
    struct ImageIndex {
        std::map<ImageKey, Image> ranges;
        uint64_t longest = 0;
    };
    // A few large arrays must not make every short write visit all smaller
    // textures. Only search starts close enough to overlap within each size class.
    std::array<ImageIndex, 4> images;
    uint64_t sequence = 0;

    static unsigned size_class(uint64_t size) {
        if (size <= 65536) return 0;
        if (size <= (4ull << 20)) return 1;
        if (size <= (256ull << 20)) return 2;
        return 3;
    }
    bool parts_on = false;
    static void add_part(std::vector<std::pair<uint64_t, uint64_t>>& v, uint64_t a, uint64_t b) {
        if (a >= b) return;
        auto it = v.begin();
        while (it != v.end() && it->second < a) ++it;
        if (it == v.end() || it->first > b) {
            it = v.insert(it, {a, b});
        } else {
            it->first = std::min(it->first, a), it->second = std::max(it->second, b);
            auto next = std::next(it);
            while (next != v.end() && next->first <= it->second) it->second = std::max(it->second, next->second), next = v.erase(next);
        }
    }
    void note_images(uint64_t lo, uint64_t hi, const Position& write) {
        for (auto& index : images) {
            if (index.ranges.empty() || hi <= index.ranges.begin()->first.first) continue;
            const uint64_t start = lo < index.longest ? 0 : lo - index.longest + 1;
            if (index.ranges.rbegin()->first.first < start) continue;
            auto it = index.ranges.lower_bound({start, 0});
            for (; it != index.ranges.end() && it->first.first < hi; ++it) {
                auto& image = it->second;
                if (lo >= image.end) continue;
                image.write = std::max(image.write, write);
                const auto value = std::get<0>(write);
                if (image.draw < write && (!image.first_write || value < image.first_write))
                    image.first_write = value;
                if (parts_on && image.draw < write) add_part(image.wr[value], std::max(lo, it->first.first), std::min(hi, image.end));
            }
        }
    }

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
        while (finished.size() > max_ranges) {
            auto oldest_address = finished.begin();
            finished_floor = std::max(finished_floor, oldest_address->second.value);
            finished.erase(oldest_address);
        }
    }

public:
    /// Whether the parts a drawn image's writes cover are noted (parts_since): only its reader asks for them.
    void keep_parts(bool on) { parts_on = on; }
    void watch(uint32_t id, uint64_t lo, uint64_t hi) {
        if (!id || lo >= hi) return;
        auto& index = images[size_class(hi - lo)];
        const auto [it, fresh] = index.ranges.try_emplace({lo, id});
        if (fresh) it->second.end = hi;
        index.longest = std::max(index.longest, hi - lo);
    }
    void drew(uint32_t id, uint64_t lo, uint64_t hi, uint64_t value, uint64_t segment = 0) {
        if (!id || lo >= hi) return;
        auto& ranges = images[size_class(hi - lo)].ranges;
        auto it = ranges.find({lo, id});
        if (it == ranges.end()) return;
        auto& image = it->second;
        const Position draw{value, segment, ++sequence};
        if (draw < image.draw) return;  // an earlier segment recorded on a later worker
        image.draw = draw;
        image.first_write = image.write > draw ? std::get<0>(image.write) : 0;
        image.wr.erase(image.wr.begin(), image.write > draw ? image.wr.lower_bound(value) : image.wr.upper_bound(value));
    }
    void forget(uint32_t id, uint64_t lo, uint64_t hi) {
        if (id && lo < hi) images[size_class(hi - lo)].ranges.erase({lo, id});
    }

    void record(uint64_t lo, uint64_t hi, uint64_t value, uint64_t segment = 0) {
        if (lo >= hi) return;
        note_images(lo, hi, Position{value, segment, ++sequence});
        if (pending_ranges == max_ranges) {
            overflow_first = std::min(overflow_first, value);
            overflow_last = std::max(overflow_last, value);
            return;
        }
        auto& ranges = pending[value];
        auto next = ranges.upper_bound(lo);
        if (next != ranges.begin()) {
            auto prev = std::prev(next);
            if (prev->second >= hi) return;
            if (prev->second >= lo) {
                lo = prev->first;
                ranges.erase(prev);
                --pending_ranges;
            }
        }
        while (next != ranges.end() && next->first <= hi) {
            hi = std::max(hi, next->second);
            next = ranges.erase(next);
            --pending_ranges;
        }
        ranges.emplace_hint(next, lo, hi);
        ++pending_ranges;
    }

    void complete(uint64_t value) {
        completed = std::max(value, completed);
        if (overflow_first <= value && overflow_first <= overflow_last) {
            finished_floor = std::max(finished_floor, std::min(value, overflow_last));
            if (value >= overflow_last) {
                overflow_first = UINT64_MAX;
                overflow_last = 0;
            } else {
                overflow_first = value + 1;
            }
        }
        auto batch = pending.begin();
        while (batch != pending.end() && batch->first <= value) {
            for (auto [lo, hi] : batch->second) publish(lo, hi, batch->first);
            pending_ranges -= batch->second.size();
            batch = pending.erase(batch);
        }
    }

    /// The parts of [lo, hi) the writes newest() answers for cover. False: not known (take it all).
    template <class Out> bool parts_since(uint64_t lo, uint64_t hi, uint64_t seen, uint32_t drawn_id, Out& out) const {
        out.clear();
        if (lo >= hi) return false;
        if (drawn_id) {
            const auto& ranges = images[size_class(hi - lo)].ranges;
            auto it = ranges.find({lo, drawn_id});
            if (it == ranges.end() || it->second.wr.empty()) return false;
            std::vector<std::pair<uint64_t, uint64_t>> ranges_done;
            for (const auto& [value, parts] : it->second.wr) {
                if (value > completed) break;
                if (value <= seen) continue;
                for (const auto& r : parts) add_part(ranges_done, r.first, r.second);
            }
            for (const auto& r : ranges_done)
                if (r.first < hi && r.second > lo) out.push_back({std::max(lo, r.first), std::min(hi, r.second)});
            return !out.empty();
        }
        if (finished_floor > seen) return false;
        auto it = finished.upper_bound(lo);
        if (it != finished.begin()) --it;
        for (; it != finished.end() && it->first < hi; ++it) {
            if (lo >= it->second.end || it->second.value <= seen) continue;
            const uint64_t a = std::max(lo, it->first), b = std::min(hi, it->second.end);
            if (!out.empty() && out.back().second >= a) out.back().second = std::max(out.back().second, b);
            else out.push_back({a, b});
        }
        return !out.empty();
    }
    /// A drawn image stays the GPU's after its write `found`: only a later write is found again.
    void taken(uint32_t id, uint64_t lo, uint64_t hi, uint64_t found) {
        if (!id || lo >= hi) return;
        auto& ranges = images[size_class(hi - lo)].ranges;
        auto it = ranges.find({lo, id});
        if (it == ranges.end()) return;
        auto& image = it->second;
        image.wr.erase(image.wr.begin(), image.wr.upper_bound(found));
        if (parts_on) image.first_write = image.wr.empty() ? 0 : image.wr.begin()->first;
        else if (std::get<0>(image.write) > found) image.first_write = std::get<0>(image.write);
        else image.first_write = 0;
    }

    uint64_t newest(uint64_t lo, uint64_t hi, uint32_t drawn_id = 0) const {
        if (lo >= hi) return 0;
        if (drawn_id) {
            const auto& ranges = images[size_class(hi - lo)].ranges;
            auto it = ranges.find({lo, drawn_id});
            if (it == ranges.end() || it->second.first_write > completed) return 0;
            return it->second.first_write;
        }
        auto it = finished.upper_bound(lo);
        if (it != finished.begin()) --it;
        uint64_t newest = finished_floor;
        for (; it != finished.end() && it->first < hi; ++it)
            if (lo < it->second.end) newest = std::max(newest, it->second.value);
        return newest;
    }
};
}  // namespace mkwvk
