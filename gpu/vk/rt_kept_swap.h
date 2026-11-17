// A remembered copy that something has taken the place of (docs/ray-tracing.md, "Kept copies a level of detail has replaced"; keptswap=0|1): a level of detail the game swapped out stays in the remembered set and its silhouette is a
// block in the sun's shadow (a tree's flat far picture beside the crown that replaced it). Absence is no proof (the game culls what is hidden behind a house; a cascade is fitted to the view): what tells a swap from culling is that something
// stands where the copy stood and began to be drawn when the copy stopped, and was never drawn together with it. The parts of one building are drawn together, the levels of one tree never are.
//   A is replaced by B when: B's sphere is where A's was (their centres within 0.35 of the sum of their radii, the radii within a factor of 6), B's drawing began within `window` frames of A's last draw (before it or after), and A and B were
//   never drawn in the same frame by the pre-pass. B may itself be a kept copy (the far picture of a tree that went to its crown that went to its parts: each replaced by the next). When in doubt: kept.
// Nothing of Vulkan here (tests/test_rt_kept_swap.cpp builds it).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_set>

namespace mkwvk::rt::kept_swap {

struct Entry {
    uint64_t key = 0;
    float c[3] = {}, r = 0.0f;   // (the sphere of its geometry in the world)
    uint64_t seen = 0;           // (the frame the pre-pass last drew it)
    uint64_t streak = 0;         // (the frame its current run of draws began: it was not drawn the frame before)
};

inline uint64_t pair_key(uint64_t a, uint64_t b) {
    if (a > b) std::swap(a, b);
    uint64_t h = a * 0x9e3779b97f4a7c15ull ^ (b + 0x7f4a7c15ull + (a << 6) + (a >> 2));
    return h * 0xff51afd7ed558ccdull;
}

/// The pairs that were drawn in the same frame while their spheres overlapped: capped, so a long session cannot grow it without end. **Past the cap a pair is not learnt, which means LESS protection, not more** (the first run of the rule
/// filled 400,000 in a dense street and let 3,000 to 5,900 copies go an interval): a full history says nothing, and `replaces` refuses
class CoDrawn {
public:
    static constexpr size_t kCap = 400000;
    void add(uint64_t a, uint64_t b) {
        if (set_.size() < kCap) set_.insert(pair_key(a, b));
    }
    bool has(uint64_t a, uint64_t b) const { return set_.count(pair_key(a, b)) != 0; }
    size_t size() const { return set_.size(); }
    bool full() const { return set_.size() >= kCap; }
    void clear() { set_.clear(); }

private:
    std::unordered_set<uint64_t> set_;
};

inline float distance(const Entry& a, const Entry& b) {
    return std::sqrt((a.c[0] - b.c[0]) * (a.c[0] - b.c[0]) + (a.c[1] - b.c[1]) * (a.c[1] - b.c[1]) + (a.c[2] - b.c[2]) * (a.c[2] - b.c[2]));
}

/// Whether two spheres overlap (they could be drawn together)
inline bool overlap(const Entry& a, const Entry& b) { return distance(a, b) < a.r + b.r; }

/// B stands where A stood: their centres near each other against their sizes, and of the same order of size
inline bool stands_where(const Entry& a, const Entry& b) {
    if (!(a.r > 0.0f) || !(b.r > 0.0f)) return false;
    const float ratio = a.r > b.r ? a.r / b.r : b.r / a.r;
    return ratio <= 6.0f && distance(a, b) < 0.35f * (a.r + b.r);
}

/// A is replaced by B
inline bool replaces(const Entry& b, const Entry& a, const CoDrawn& together, uint64_t window = 8) {
    if (together.full() || a.key == b.key || !stands_where(a, b)) return false;
    if (together.has(a.key, b.key)) return false;
    const uint64_t lo = a.seen > window ? a.seen - window : 0;
    return b.streak >= lo && b.streak <= a.seen + window;
}

}  // namespace mkwvk::rt::kept_swap
