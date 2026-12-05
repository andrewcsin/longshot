// BC images kept in system memory (vk_texture.cpp): an ASTC texture kept as BC3 or BC7 that the budget evicts has its image
// copied into a buffer in system memory first, by its blocks' hash and shape (astc_reuse.h); made again with the same blocks,
// it takes that copy back by a GPU copy instead of a decode and a BC encode. Only cards that evict pay anything: nothing is
// kept before an eviction. Off unless RX_VK_BC_KEEP_MB is set (the memory kept at most; auto: the default size below): no
// gain where measured, a few more slow frames at the evictions (the PR's Measurements), so for testers on smaller cards.
// RX_VK_BC_KEEP_PRESENT_MB caps the bytes one present copies (PresentBudget). The copies' memory is made all at once, by a
// thread of its own, at the first eviction (vk_texture.cpp keep_memory), not by the replay thread copy by copy.
// RX_VK_BC_KEEP_AHEAD_MB copies the long-unused ones a few MB a pass before they are evicted (keep_ahead_bytes).
// tests/test_bc_keep.py
#pragma once
#include "astc_reuse.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <list>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bc_keep {

constexpr uint64_t kMaxDefault = 1024ull << 20;   // (1 GB at most unless RX_VK_BC_KEEP_MB says otherwise)

/// The memory kept at most: none unless RX_VK_BC_KEEP_MB is set; its MB when a number (0: none); "auto": none on an
/// integrated GPU (its VRAM is the system memory: the copy would hold the same bytes twice), else a sixteenth of the system
/// memory, 1 GB at most
inline uint64_t cap_bytes(const char* env, bool integrated, uint64_t ram) {
    if (!env || !*env) return 0;
    if (std::string_view(env) != "auto") return (uint64_t)std::strtoull(env, nullptr, 10) << 20;
    if (integrated) return 0;
    return std::min(kMaxDefault, ram / 16);
}

/// The bytes of one level of a BC3 or BC7 image (16-byte blocks of 4 x 4), all its layers
inline uint64_t level_bytes(uint32_t w, uint32_t h, uint32_t layers) {
    return (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * 16 * layers;
}

/// The bytes one present may copy at most (RX_VK_BC_KEEP_PRESENT_MB, its MB): unset or 0, no limit
inline uint64_t present_bytes(const char* env) {
    return env && *env ? (uint64_t)std::strtoull(env, nullptr, 10) << 20 : 0;
}

/// One present's copies: one fits while that present's copies stay within the budget (0: no limit), a new present starting
/// from nothing; an evicted image that does not fit is not kept. Also what was copied: the presents that copied anything,
/// the most one present copied
class PresentBudget {
public:
    void set(uint64_t bytes) { budget = bytes; }
    /// Whether `bytes` more fit in present `present`'s budget
    bool fits(uint64_t present, uint64_t bytes) {
        if (present != at) at = present, spent = 0;
        return !budget || spent + bytes <= budget;
    }
    /// `bytes` copied in the present fits() saw last
    void spend(uint64_t bytes) {
        if (!spent && bytes) presents++;
        spent += bytes;
        most = std::max(most, spent);
    }
    uint64_t presents_copying() const { return presents; }
    uint64_t most_bytes() const { return most; }

private:
    uint64_t budget = 0, at = 0, spent = 0, presents = 0, most = 0;
};

/// The kept copies, least recently used first out. T: what a copy is (its buffer); a copy dropped to make room, or by clear,
/// goes to the caller, who destroys it once the GPU is done with it
template <class T>
class Kept {
public:
    void set_cap(uint64_t bytes) { cap = bytes; }
    uint64_t cap_bytes() const { return cap; }
    uint64_t bytes() const { return held; }
    size_t size() const { return lru.size(); }

    /// The copy with these blocks and this shape, made the most recent; null when there is none. The pointer holds until the
    /// next put or clear
    T* find(uint64_t hash, const astc_reuse::Shape& shape) {
        auto it = at(hash, shape);
        if (it == lru.end()) return nullptr;
        lru.splice(lru.begin(), lru, it);
        return &it->value;
    }
    bool has(uint64_t hash, const astc_reuse::Shape& shape) const {
        auto [a, b] = by_hash.equal_range(hash);
        for (auto i = a; i != b; ++i)
            if (i->second->shape == shape) return true;
        return false;
    }
    /// RX_VK_BC_KEEP_QUARTER=1: no copy over a quarter of the cap (as #2273), so one big image does not push most of the
    /// others out. Off: measured at 128 MB it took back a third less on an RTX 3060 Laptop, no fewer slow frames; kept for
    /// testers with very little memory to spare
    void set_quarter(bool on) { quarter = on; }
    /// Whether a copy of `bytes` would be kept: not one already kept, nor one over the whole cap (a quarter of it: set_quarter)
    bool wanted(uint64_t hash, const astc_reuse::Shape& shape, uint64_t bytes) const {
        return bytes && bytes <= (quarter ? cap / 4 : cap) && !has(hash, shape);
    }
    /// Keeps a copy (wanted() said so): the least recently used ones go into `dropped` until it fits
    void put(uint64_t hash, const astc_reuse::Shape& shape, uint64_t bytes, T value, std::vector<T>& dropped) {
        make_room(bytes, dropped);
        lru.push_front(Entry{hash, shape, bytes, value});
        by_hash.emplace(hash, lru.begin());
        held += bytes;
    }
    /// The least recently used ones into `dropped` until `bytes` more fit (before their memory is taken: put then drops none)
    void make_room(uint64_t bytes, std::vector<T>& dropped) {
        while (!lru.empty() && held + bytes > cap) drop_last(dropped);
    }
    void clear(std::vector<T>& dropped) {
        while (!lru.empty()) drop_last(dropped);
    }

private:
    struct Entry {
        uint64_t hash;
        astc_reuse::Shape shape;
        uint64_t bytes;
        T value;
    };
    using It = typename std::list<Entry>::iterator;
    It at(uint64_t hash, const astc_reuse::Shape& shape) {
        auto [a, b] = by_hash.equal_range(hash);
        for (auto i = a; i != b; ++i)
            if (i->second->shape == shape) return i->second;
        return lru.end();
    }
    void drop_last(std::vector<T>& dropped) {
        It last = std::prev(lru.end());
        auto [a, b] = by_hash.equal_range(last->hash);
        for (auto i = a; i != b; ++i)
            if (i->second == last) {
                by_hash.erase(i);
                break;
            }
        held -= last->bytes;
        dropped.push_back(last->value);
        lru.erase(last);
    }
    std::list<Entry> lru;   // (front: the most recent)
    std::unordered_multimap<uint64_t, It> by_hash;
    uint64_t cap = 0, held = 0;
    bool quarter = false;
};

} // namespace bc_keep
