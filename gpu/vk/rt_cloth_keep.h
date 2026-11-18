// The swaying cloth's capture table (docs/ray-tracing.md, "The swaying cloth"): which entry a captured draw belongs to, which entries stand as casters while their draw is not issued, and who gets a mesh
// slot. Pure logic, built by tests/test_rt_cloth_keep.cpp (the tent's pieces as the probes name them) and used by vk_rt_scene.cpp. Nothing of Vulkan here.
//
// Why a table of its own: a mesh slot (the GPU's per-draw count words, kMeshSlots = 1024) was taken once for each entry and never given back, so every cloth piece the session ever drew (the tree
// far LODs of Hyrule Field, the banners of the Deku tree, the temple's) used one for good, and in the Market a new tent piece found none: "52 draws taken, 41 in the top level" (play-1118-125126).
#pragma once

#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mkwvk::rt::cloth_keep {

inline uint64_t mix(uint64_t h, uint64_t v) { return (h ^ (v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2))) * 1099511628211ull; }

/// A draw's index stream and range, as stable as the cloth's mesh: its vertex stream may be a transient buffer the game moves, its indices are not
inline uint64_t shape_of(uint64_t index_buffer, int32_t count, int32_t base_vertex, uint32_t index_type) {
    uint64_t h = mix(0x5a9eull, index_buffer);
    h = mix(h, static_cast<uint64_t>(static_cast<uint32_t>(count)));
    h = mix(h, static_cast<uint64_t>(static_cast<uint32_t>(base_vertex)));
    return mix(h, index_type);
}

/// A swaying draw's place: its program and its world translation to 1/8 m, with its shape when `by_shape` (clothkey=1). The pieces of a tent or a banner stand in one world chunk's matrix: by place
/// alone they have one place, and are told apart by the order of the frame's draws, which changes as the camera turns
inline uint64_t place_of(uint64_t program, uint64_t shape, const float m[12], bool by_shape) {
    uint64_t h = mix(by_shape ? mix(program, shape) : program, 0xc10741ull);
    for (const int i : {3, 7, 11}) h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(std::floor(m[i] * 8.0f))));
    return h;
}

/// The entry's key: the place and the pass (a camera draw and a cascade's draw of one piece are two entries), and the draw's number among those of the same place and pass this frame
inline uint64_t entry_key(uint64_t place, bool cascade, uint32_t nth) { return mix(mix(place, cascade ? 0xfeedbacc1ull : 0xfeedbacc2ull), nth); }

/// What a table row holds
struct Rec {
    uint64_t key = 0;
    uint32_t slot = 0;
    uint64_t used = 0;     // (the frame its draw was last captured)
    uint64_t shape = 0;    // (the shape that wrote it last: a different one under one key is a collision)
    bool has_bottom = false;   // (its bottom level is built)
};

/// The slots: taken in order, given back to a free list; none left is 0. Slot 0 is no slot
struct SlotPool {
    uint32_t capacity = 1024;
    uint32_t next = 1;
    std::vector<uint32_t> freed;
    uint32_t take() {
        if (!freed.empty()) {
            const uint32_t s = freed.back();
            freed.pop_back();
            return s;
        }
        return next < capacity ? next++ : 0;
    }
    void give(uint32_t s) { if (s) freed.push_back(s); }
    uint32_t in_use() const { return next - 1 - static_cast<uint32_t>(freed.size()); }
};

/// The entry to give up for room: the one captured longest ago (ties: the smaller key, so the answer does not depend on the table's order); `now - used > keep` ones go before any younger one
inline bool victim(const std::vector<Rec>& recs, uint64_t now, uint64_t keep, uint64_t* key) {
    bool any = false;
    uint64_t best_used = 0, best_key = 0;
    for (const Rec& r : recs) {
        if (!r.slot) continue;
        const bool expired = now - r.used > keep;
        const bool better = !any || (expired && !(now - best_used > keep)) || (expired == (now - best_used > keep) && (r.used < best_used || (r.used == best_used && r.key < best_key)));
        if (better) any = true, best_used = r.used, best_key = r.key;
    }
    if (any) *key = best_key;
    return any;
}

/// Which entries stand this frame without their draw: not issued now, built, captured within `keep` frames
inline void select_kept(const std::vector<Rec>& recs, const std::unordered_set<uint64_t>& issued, uint64_t now, uint64_t keep, std::vector<uint64_t>& out) {
    for (const Rec& r : recs)
        if (r.has_bottom && !issued.count(r.key) && now - r.used <= keep) out.push_back(r.key);
}

}   // namespace mkwvk::rt::cloth_keep
