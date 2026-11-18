// SPDX-License-Identifier: GPL-3.0-or-later
// THE SUN THROUGH A CONFIRMED OPENING (vk_rt_emitters.cpp, vk_rt_scene.cpp's marked block, shaders/rt_pt.comp; docs/ray-tracing.md). The window glass is an opaque instance of the ray scene (its depth pre-pass twin), so the sun's ray from a
// receiver in the hall stops at it: no direct sun, no crisp shadow. When an opening is CONFIRMED (the sky measured behind it, a pane of the glow family measured by the emission guide, a picked glass) the instances of its object block
// that stand in the opening's footprint get the mask kPassMask, which the sun's, the sky's, the lights' and the eye's rays leave out (0x9f and 0x17 have no 0x20: the instance class `late`), and the pane drops the sun's part of its far-face
// term: the sun is counted once, by the ray that passes. Nothing of Vulkan here, so that tests/test_rt_sunpass.cpp can run it.
//   the set's life  confirm (an opening's draw is taken: its object block and footprint), seen (the same draw again), expire (unseen for kKeep frames: let go), clear (the area was left)
//   what passes     an instance of a confirmed block whose world box lies in the footprint: within kLayer of the pane's plane and inside its disc (the pane's own layers, its twin); anything else of the block (a door, a frame's far
//                   part, a shutter) keeps its mask
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace rt_sunpass {

constexpr uint64_t kKeep = 900;          // (frames a confirmed opening stays while its draw is not seen)
constexpr float kLayer = 0.25f;          // (metres either side of the pane's plane that its twin may stand: the pane's sandwich is 12 to 16 cm)
constexpr size_t kFootprintsMax = 8;     // (panes of one object block)
constexpr uint8_t kPassMask = 0x20;      // (the instance class `late`: no ray of the mode asks for it; a probe ray with this mask counts the sun rays that passed)

struct Footprint {
    float centre[3]{}, normal[3]{}, radius = 0.0f;
};
inline bool fits(const Footprint& f, const float lo[3], const float hi[3]) {
    float c[3], half[3];
    for (int i = 0; i < 3; i++) c[i] = 0.5f * (lo[i] + hi[i]), half[i] = 0.5f * (hi[i] - lo[i]);
    const float along = (c[0] - f.centre[0]) * f.normal[0] + (c[1] - f.centre[1]) * f.normal[1] + (c[2] - f.centre[2]) * f.normal[2];
    const float reach = half[0] * std::fabs(f.normal[0]) + half[1] * std::fabs(f.normal[1]) + half[2] * std::fabs(f.normal[2]);   // (the box's half extent along the normal)
    if (std::fabs(along) > kLayer + reach) return false;
    const float dx = c[0] - f.centre[0], dy = c[1] - f.centre[1], dz = c[2] - f.centre[2];
    const float diag = std::sqrt(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]);
    return std::sqrt(dx * dx + dy * dy + dz * dz) <= f.radius + diag;
}

class Set {
public:
    /// An opening's draw was taken: its object block and its footprint. true when the block is new (the instances' rows are to be written again)
    bool confirm(uint64_t block, const Footprint& f, uint64_t frame) {
        if (!block) return false;
        Entry& e = blocks_[block];
        const bool fresh = e.prints.empty();
        e.seen = frame;
        bool known = false;
        for (const Footprint& p : e.prints)
            known = known || (std::fabs(p.centre[0] - f.centre[0]) < 0.5f && std::fabs(p.centre[1] - f.centre[1]) < 0.5f && std::fabs(p.centre[2] - f.centre[2]) < 0.5f);
        if (!known && e.prints.size() < kFootprintsMax) e.prints.push_back(f), version_++;
        if (fresh) version_++;
        return fresh;
    }
    /// The block's draw was seen again (without a new footprint)
    void seen(uint64_t block, uint64_t frame) {
        const auto it = blocks_.find(block);
        if (it != blocks_.end()) it->second.seen = frame;
    }
    /// Blocks unseen for kKeep frames are let go; the number
    size_t expire(uint64_t frame) {
        size_t gone = 0;
        for (auto it = blocks_.begin(); it != blocks_.end();) {
            if (frame > it->second.seen + kKeep) it = blocks_.erase(it), gone++;
            else ++it;
        }
        if (gone) version_++;
        return gone;
    }
    size_t clear() {
        const size_t n = blocks_.size();
        blocks_.clear();
        if (n) version_++;
        return n;
    }
    bool contains(uint64_t block) const { return blocks_.count(block) != 0; }
    /// Does an instance of this object block with this world box pass the sun?
    bool passes(uint64_t block, const float lo[3], const float hi[3]) const {
        const auto it = blocks_.find(block);
        if (it == blocks_.end()) return false;
        for (const Footprint& f : it->second.prints)
            if (fits(f, lo, hi)) return true;
        return false;
    }
    size_t size() const { return blocks_.size(); }
    uint64_t version() const { return version_; }

private:
    struct Entry {
        std::vector<Footprint> prints;
        uint64_t seen = 0;
    };
    std::unordered_map<uint64_t, Entry> blocks_;
    uint64_t version_ = 0;
};

/// The mask an instance gets: kPassMask when the word is on and it passes, else what it had
inline uint8_t instance_mask(uint8_t had, bool sunpass_on, bool in_set_and_footprint) { return sunpass_on && in_set_and_footprint ? kPassMask : had; }
/// Does a ray of this mask meet an instance of that mask (the hardware's rule)
inline bool ray_meets(uint8_t ray_mask, uint8_t instance) { return (ray_mask & instance) != 0; }
/// The pane's far-face term keeps the sun's part unless the sun passes the opening (the ray counts it): one sun, once
inline bool far_face_keeps_sun(bool pane_sun_passes_flag) { return !pane_sun_passes_flag; }

}   // namespace rt_sunpass
