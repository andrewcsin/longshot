// SPDX-License-Identifier: GPL-3.0-or-later
// The slots of the ray tracing scene's bindless table of the game's textures (vk_rt_bindless.cpp): which key has which slot, when a slot is let go and
// when it may be given again. Nothing of Vulkan here, so that tests/test_rt_hitrec.cpp can run it on its own. Ported from the earlier prototype's SlotTable
// (never merged), without its clear(): the views a slot names are asked for again every frame, a key that changed gets another slot, and no
// descriptor is rewritten while a frame that may read it is in flight.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace rt_bindless {

constexpr uint32_t kMaxSlots = 8192;       // (descriptors in the table at most)
constexpr uint32_t kMinSlots = 256;        // (a device that allows fewer runs without textures)
constexpr uint64_t kIdleFrames = 8;        // (a slot is let go when no frame used it for more than this many: no frame in flight reads it)

/// The slots a key (a texture's id and the view it was resolved to) has, from its first use until no frame used it for more than kIdleFrames.
/// Slot numbers are 0 .. capacity - 1. A let-go slot is given again at once (the idle frames were its quarantine)
class SlotTable {
public:
    static constexpr int kFull = -1;
    explicit SlotTable(uint32_t capacity = kMaxSlots) : capacity_(capacity) {}
    /// The key's slot at `frame` (kFull: the table is full). *fresh: the slot was just given, its descriptor is to be written
    int slot_for(uint64_t key, uint64_t frame, bool* fresh = nullptr) {
        if (fresh) *fresh = false;
        const auto it = used_.find(key);
        if (it != used_.end()) return it->second.used = frame, it->second.drawn = frame, static_cast<int>(it->second.slot);
        uint32_t slot;
        if (!free_.empty()) {
            slot = free_.back();
            free_.pop_back();
        } else if (next_ < capacity_) {
            slot = next_++;
        } else {
            return kFull;
        }
        auto& u = used_[key] = {slot, frame, frame};
        if (by_slot_.size() <= slot) by_slot_.resize(capacity_, nullptr), given_.resize(capacity_, 0);
        by_slot_[slot] = &u;   // (the map's nodes stay where they are until erased)
        given_[slot]++;
        if (fresh) *fresh = true;
        return static_cast<int>(slot);
    }
    /// How many times the slot has been given to a key: a record that names a slot keeps this with it, and a slot let go and given again to another texture is not its slot any more
    uint32_t given(uint32_t slot) const { return slot < given_.size() ? given_[slot] : 0; }
    /// A slot is in use at `frame`, by a record that names it and need not ask for its key (a kept instance's): false when no key holds it, or (`incarnation` not 0) it was given again since
    bool touch(uint32_t slot, uint64_t frame, uint32_t incarnation = 0) {
        if (slot >= by_slot_.size() || !by_slot_[slot] || (incarnation && given_[slot] != incarnation)) return false;
        by_slot_[slot]->used = std::max(by_slot_[slot]->used, frame);
        return true;
    }
    /// Lets go of the slots no frame used for more than kIdleFrames frames; their numbers go to `freed` (their descriptors are to be written as the dummy)
    size_t expire(uint64_t frame, std::vector<uint32_t>* freed = nullptr) {
        size_t n = 0;
        for (auto it = used_.begin(); it != used_.end();) {
            if (frame > it->second.used && frame - it->second.used > kIdleFrames) {
                free_.push_back(it->second.slot);
                by_slot_[it->second.slot] = nullptr;
                if (freed) freed->push_back(it->second.slot);
                it = used_.erase(it);
                n++;
            } else {
                ++it;
            }
        }
        return n;
    }
    size_t used() const { return used_.size(); }
    /// Slots in use within kIdleFrames that no key was asked for in that time: held by a kept record's touch alone
    size_t held_by_touch(uint64_t frame) const {
        size_t n = 0;
        for (const auto& u : used_)
            if (frame <= u.second.used + kIdleFrames && frame > u.second.drawn + kIdleFrames) n++;
        return n;
    }
    uint32_t capacity() const { return capacity_; }
    /// Whether a slot is held by a key now
    bool is_held(uint32_t slot) const {
        for (const auto& u : used_)
            if (u.second.slot == slot) return true;
        return false;
    }

private:
    struct Used {
        uint32_t slot;
        uint64_t used;
        uint64_t drawn = 0;   // (the last frame a key was asked for: a slot used and not drawn is held by kept records' touches alone)
    };
    uint32_t capacity_, next_ = 0;
    std::unordered_map<uint64_t, Used> used_;
    std::vector<Used*> by_slot_;
    std::vector<uint32_t> given_;   // (by slot: how many keys it has had)
    std::vector<uint32_t> free_;
};

/// How many descriptors the table may have on a device: kMaxSlots, or less by the update-after-bind limits (the sampled images a pass may have in all,
/// per stage and per set, and its resources in all), some of which the pass's own images and buffers use
inline uint32_t slots_for_limits(uint32_t per_stage_images, uint32_t per_set_images, uint32_t per_stage_resources) {
    uint32_t n = kMaxSlots;
    n = std::min(n, per_stage_images > 16 ? per_stage_images - 16 : 0u);
    n = std::min(n, per_set_images > 16 ? per_set_images - 16 : 0u);
    n = std::min(n, per_stage_resources > 32 ? per_stage_resources - 32 : 0u);
    return n;
}

/// The key of a slot: a texture's creation number and the view it was resolved to (a view made again is a key of its own: it gets a slot of its own)
inline uint64_t key_of(uint32_t texture_id, uint64_t view_handle) {
    uint64_t h = 0x7c3e1b9dull ^ texture_id;
    h ^= view_handle + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

}   // namespace rt_bindless
