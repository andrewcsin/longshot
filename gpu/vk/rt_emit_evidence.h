// SPDX-License-Identifier: GPL-3.0-or-later
// The opening evidence's table (vk_rt_emitters.cpp pane_draw, docs/ray-tracing.md "Openings by the picture"): which lit draws the rule looks at, in what order and how often. Nothing of Vulkan here, so that tests/test_rt_evidence.cpp
// can feed it the hall's draws. A lit draw that has no ordinary instance in the ray scene is a candidate for an opening; there are tens of thousands of them a second and one in a hundred is a window. The table answers
// each draw with one lookup:
//   kTooBig    the draw has more triangles than a window's model (kIndexMax / 3): not a candidate, no memory kept
//   kSkipped   the geometry has no flat window-sized island (kForever, until the area or the glass set changes) or its colour behind was not the sky's (kRefuse frames)
//   kDeferred  a geometry the table has not seen, past the frame's bound (kAsks new ones a frame): it waits for a later frame
//   kSearch    a new geometry within the bound: its islands are searched now
//   kKnown     a geometry that has a flat window-sized island: always looked at (it holds a lane when it may, kLanes at most, and is measured)
#pragma once

#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace rt_evidence {

constexpr uint32_t kIndexMax = 3 * 1200;   // (a window's model is a few hundred triangles, the temple's 54 and 288; a hall's stone some thousands)
constexpr uint32_t kAsks = 48;             // (new geometries searched in a frame)
constexpr size_t kLanes = 32;              // (geometries that hold a lane for their measurement at a time)
constexpr uint64_t kRefuse = 900;          // (frames a geometry whose colour behind was not the sky's is left alone)
constexpr uint64_t kForever = ~0ull;

enum class Ask : uint8_t { kTooBig, kSkipped, kDeferred, kSearch, kKnown };

struct Counts {
    uint64_t too_big = 0, skipped = 0, deferred = 0, searched = 0, known = 0;
};

class Table {
public:
    Ask ask(uint64_t geometry, uint32_t index_count, uint64_t frame) {
        if (index_count > kIndexMax) return counts_.too_big++, Ask::kTooBig;
        const auto s = skip_.find(geometry);
        if (s != skip_.end()) {
            if (frame < s->second) return counts_.skipped++, Ask::kSkipped;
            skip_.erase(s);
        }
        if (known_.count(geometry)) return counts_.known++, Ask::kKnown;
        if (frame != asks_frame_) asks_frame_ = frame, asks_ = 0;
        if (asks_ >= kAsks) return counts_.deferred++, Ask::kDeferred;
        asks_++;
        return counts_.searched++, Ask::kSearch;
    }
    /// After the search: the geometry has no flat window-sized island (left alone until clear()), or has one (known)
    void no_window(uint64_t geometry) { skip_[geometry] = kForever, known_.erase(geometry), lanes_.erase(geometry); }
    void window(uint64_t geometry) { known_.insert(geometry); }
    /// May the geometry hold a lane for its measurement (the cap; the ones that hold one keep it)
    bool lane(uint64_t geometry) {
        if (lanes_.count(geometry)) return true;
        if (lanes_.size() >= kLanes) return false;
        return lanes_.insert(geometry).second;
    }
    /// The colour behind was not the sky's: left alone for kRefuse frames, its lane let go
    void not_sky(uint64_t geometry, uint64_t frame) { skip_[geometry] = frame + kRefuse, known_.erase(geometry), lanes_.erase(geometry); }
    void clear() { skip_.clear(), known_.clear(), lanes_.clear(); }
    size_t known() const { return known_.size(); }
    size_t lanes() const { return lanes_.size(); }
    size_t skipped() const { return skip_.size(); }
    const Counts& counts() const { return counts_; }

private:
    std::unordered_map<uint64_t, uint64_t> skip_;
    std::unordered_set<uint64_t> known_, lanes_;
    uint64_t asks_frame_ = ~0ull;
    uint32_t asks_ = 0;
    Counts counts_;
};

}   // namespace rt_evidence
