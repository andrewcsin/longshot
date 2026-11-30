// (longshot) The stages already parsed and lowered, by their bytes (vk_shader.cpp read_live_code). tests/test_parse_cache.py
//
// A draw's stages are parsed and lowered to Maxwell once per program serial (codes_of), and a serial's lowered stages go
// when the game frees the program. Arriving in a new area, the game frees its programs and makes new ones of code it had
// before: new serials, the same bytes. The 32-slot ring in read_live_code holds only weak references, so a stage whose
// programs were all freed was parsed and lowered again: ~85 ms of the replay thread an arrival on an RX 6800 (program_pick >
// codes_of > read_live_code > parse_code > LowerToMaxwell). This keeps the lowered stages themselves, by the stage's code
// key and a variant (what else parse_code reads that can change: dev.native_mma), and compares the stored bytes before it
// answers, so two packages whose keys collide each keep their own. Least recently used first out, past a budget in bytes:
// what an entry holds (its control section and code area, the lowered code, the entry itself). A value let go here lives
// on while a program or a translation job still holds it.
//
// Thread-safe on its own mutex, which is never held across a parse: find, parse without it, insert. Two threads that parse
// the same bytes at once both insert, and the second gets the first's value back (the same output either way).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mkwvk {

class ParseCache {
public:
    using Value = std::shared_ptr<const void>;
    /// What an entry holds besides its bytes and its value: the list node, the index's node, the vectors' heads
    static constexpr size_t kEntryOverhead = 128;
    struct Stats {
        int64_t hits = 0, misses = 0;   // (finds answered, and not)
        int64_t kept = 0;               // (inserts that added an entry)
        int64_t evicted = 0;            // (entries let go for the budget)
        int64_t too_large = 0;          // (inserts not kept: one entry over an eighth of the budget)
        size_t entries = 0, bytes = 0, budget = 0;
    };

    explicit ParseCache(size_t budget) : budget_(budget) {}
    ParseCache(const ParseCache&) = delete;
    ParseCache& operator=(const ParseCache&) = delete;

    /// The value kept for exactly these bytes and this variant (empty: none); a hit becomes the most recently used
    Value find(uint64_t key, uint32_t variant, const uint8_t* control, size_t control_size, const uint8_t* area,
               size_t area_size) {
        std::lock_guard lk(mu_);
        if (const auto it = locate(key, variant, control, control_size, area, area_size); it != lru_.end()) {
            lru_.splice(lru_.begin(), lru_, it);
            hits_++;
            return it->value;
        }
        misses_++;
        return {};
    }

    /// Keeps value for these bytes and this variant; held: what the value holds, in bytes. Returns the value to use: the
    /// one already kept for the same bytes when another thread inserted it first, else value. An entry over an eighth of
    /// the budget is not kept (value returned all the same)
    Value insert(uint64_t key, uint32_t variant, const uint8_t* control, size_t control_size, std::vector<uint8_t> area,
                 Value value, size_t held) {
        const size_t weight = held + control_size + area.size() + kEntryOverhead;
        std::lock_guard lk(mu_);
        if (const auto it = locate(key, variant, control, control_size, area.data(), area.size()); it != lru_.end()) {
            lru_.splice(lru_.begin(), lru_, it);
            return it->value;
        }
        if (weight > budget_ / 8) {
            too_large_++;
            return value;
        }
        lru_.push_front(Entry{key, variant, weight, std::vector<uint8_t>(control, control + control_size), std::move(area), value});
        index_.emplace(key, lru_.begin());
        bytes_ += weight;
        kept_++;
        while (bytes_ > budget_ && lru_.size() > 1) evict_last();
        return value;
    }

    Stats stats() const {
        std::lock_guard lk(mu_);
        Stats s;
        s.hits = hits_, s.misses = misses_, s.kept = kept_, s.evicted = evicted_, s.too_large = too_large_;
        s.entries = lru_.size(), s.bytes = bytes_, s.budget = budget_;
        return s;
    }

private:
    struct Entry {
        uint64_t key;
        uint32_t variant;
        size_t weight;
        std::vector<uint8_t> control, area;
        Value value;
    };
    using List = std::list<Entry>;

    List::iterator locate(uint64_t key, uint32_t variant, const uint8_t* control, size_t control_size,
                                   const uint8_t* area, size_t area_size) {
        for (auto [at, end] = index_.equal_range(key); at != end; ++at) {
            const Entry& e = *at->second;
            if (e.variant == variant && e.control.size() == control_size && e.area.size() == area_size &&
                (!control_size || !std::memcmp(e.control.data(), control, control_size)) &&
                (!area_size || !std::memcmp(e.area.data(), area, area_size)))
                return at->second;
        }
        return lru_.end();
    }
    void evict_last() {
        const auto last = std::prev(lru_.end());
        for (auto [at, end] = index_.equal_range(last->key); at != end; ++at)
            if (at->second == last) {
                index_.erase(at);
                break;
            }
        bytes_ -= last->weight;
        lru_.pop_back();
        evicted_++;
    }

    mutable std::mutex mu_;
    List lru_;   // (most recently used first)
    std::unordered_multimap<uint64_t, List::iterator> index_;
    size_t budget_, bytes_ = 0;
    int64_t hits_ = 0, misses_ = 0, kept_ = 0, evicted_ = 0, too_large_ = 0;
};

/// The budget of the renderer's cache, by what its entries hold (each stage's bytes and its lowered code)
constexpr size_t kParseCacheBytes = size_t{96} << 20;

/// The renderer's cache of lowered stages (read_live_code; the 600-present line in vk_replay.cpp reads its counts)
inline ParseCache& live_parse_cache() {
    static ParseCache cache(kParseCacheBytes);
    return cache;
}

} // namespace mkwvk
