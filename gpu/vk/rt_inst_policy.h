// The ray tracing scene's persistent instance store, the logic apart from Vulkan (vk_rt_inst.h, docs/ray-tracing.md, Persistent instances).
// The scene's top level used to be made again every frame from every instance, the models the camera drew once and the static shadow
// map's casters included, though those do not change: 1.4 to 1.7 microseconds each, the kept ones' near-duplicate search more than half
// of it. Here a kept instance has a slot that lasts: its 64 bytes (a VkAccelerationStructureInstanceKHR as it is laid out), the key it
// was found by, the cells of the near-duplicate test, whether it is hidden by an instance the camera draws now, and whether a row of the
// tables that are indexed by instance number (rt::hit, the exact test's) or the instance itself has to be written again. A frame writes
// the slots that changed and nothing else. Nothing of Vulkan or the game here, so that tests/test_rt_inst.py can build and run it.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mkwvk::rt::inst {

constexpr uint32_t kNoSlot = 0xffffffffu;

/// An instance as VkAccelerationStructureInstanceKHR lays it out: 48 bytes of transform, the custom index (24 bits) and the mask (8) at
/// 48, the shader binding table offset (24) and the flags (8) at 52, the bottom level's reference at 56
struct Bytes {
    std::array<uint8_t, 64> b{};
    friend bool operator==(const Bytes&, const Bytes&) = default;
};
constexpr size_t kMaskAt = 51, kFlagsAt = 55, kReferenceAt = 56;

/// The same instance made inactive: no mask, no reference (the build leaves it out)
inline Bytes inactive(Bytes x) {
    x.b[kMaskAt] = 0;
    std::memset(x.b.data() + kReferenceAt, 0, 8);
    return x;
}

inline uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

/// What the near-duplicate test of vk_rt_scene.cpp's near_first reads of a placed geometry: its rotation to 1/256 (hashed with the
/// geometry), its place in 2 cm cells, and the rotation itself for the looser test (0.05)
struct Near {
    uint64_t gh = 0, hrot = 0;
    int64_t cell[3]{};
    float rot[9]{};
};
inline Near near_of(uint64_t gh, const float* m) {
    Near n;
    n.gh = gh;
    uint64_t h = gh ^ 0x6e3aull;
    for (int i : {0, 1, 2, 4, 5, 6, 8, 9, 10}) h = mix(h, (uint64_t)(int64_t)std::llround((double)m[i] * 256.0));
    n.hrot = h;
    for (int i = 0; i < 3; i++) n.cell[i] = (int64_t)std::floor((double)m[i * 4 + 3] / 0.02);
    for (int i = 0; i < 9; i++) n.rot[i] = m[i + i / 3];
    return n;
}
inline uint64_t cell_key(uint64_t k, int64_t x, int64_t y, int64_t z) { return mix(mix(mix(k, (uint64_t)x), (uint64_t)y), (uint64_t)z); }
inline uint64_t near_key(const Near& n, int dx, int dy, int dz) { return cell_key(n.hrot, n.cell[0] + dx, n.cell[1] + dy, n.cell[2] + dz); }
inline uint64_t loose_key(const Near& n, int dx, int dy, int dz) { return cell_key(n.gh ^ 0x51c7ull, n.cell[0] + dx, n.cell[1] + dy, n.cell[2] + dz); }
inline bool rot_close(const Near& a, const Near& b) {
    float d = 0;
    for (int i = 0; i < 9; i++) d = std::max(d, std::fabs(a.rot[i] - b.rot[i]));
    return d < 0.05f;
}

enum Kind : uint8_t { kFree = 0, kStatic = 1, kRemembered = 2 };

/// A row range [first, last] of the instance array
using Run = std::pair<uint32_t, uint32_t>;

class Store {
public:
    /// The rows a frame may use for slots, set by begin(): the instances placed this frame come after them
    uint32_t base() const { return base_; }
    uint32_t live() const { return live_; }
    uint32_t live_of(Kind k) const { return count_[k]; }
    uint32_t suppressed_now() const { return hidden_; }
    uint32_t high_water() const { return hw_; }
    Kind kind(uint32_t s) const { return s < meta_.size() ? meta_[s].kind : kFree; }
    uint64_t key_of(uint32_t s) const { return meta_[s].key; }
    const Bytes& real(uint32_t s) const { return real_[s]; }
    const Bytes& gpu(uint32_t s) const { return gpu_[s]; }
    const Bytes* gpu_data() const { return gpu_.data(); }
    const void* blas_of(uint32_t s) const { return meta_[s].blas; }
    bool hidden(uint32_t s) const { return meta_[s].hidden; }
    bool has_alpha(uint32_t s) const { return meta_[s].alpha; }
    uint8_t cls_of(uint32_t s) const { return meta_[s].cls; }
    /// Slots a frame may still make: the freed ones and the rows this frame reserved
    uint32_t room() const { return (uint32_t)free_.size() + (base_ - hw_); }
    /// The frame a slot was last hidden in (this frame: hidden by a camera instance now)
    uint64_t hidden_in(uint32_t s) const { return meta_[s].sup_frame; }
    bool urgent(uint32_t s) const { return meta_[s].urgent; }
    /// The slot is to be written again at its next look (a record it was made with is no longer to be trusted)
    void make_urgent(uint32_t s) { meta_[s].urgent = true; }
    /// Every slot is written again at its next look (a rule that sets the instances' masks changed: rt_glass_policy.h): next frame, whatever the slot's turn
    void make_all_urgent() {
        for (Meta& m : meta_) m.urgent = true;
    }
    const Near& cells(uint32_t s) const { return meta_[s].nr; }

    /// A frame begins: the rows reserved for slots are the high water mark and room for a frame's new ones, in 256s. Growing them writes the
    /// rows between inactive (they held the frame before's placed instances). `again`: every row and table row is written (a buffer made new, a gap)
    void begin(uint32_t headroom, bool again) {
        const uint32_t want = (hw_ + headroom + 255) / 256 * 256;
        if (want > base_) grow(want);
        if (again) resync();
        frame_ = ++frames_;
        sup_prev_.insert(sup_prev_.end(), sup_now_.begin(), sup_now_.end());   // (a frame that never settled leaves its hidden to this one)
        sup_now_.clear();
    }
    /// The frame's slots are decided: instances no longer hidden by a camera instance show again
    void settle() {
        for (uint32_t s : sup_prev_)
            if (meta_[s].kind != kFree && meta_[s].sup_frame != frame_ && meta_[s].hidden) {
                meta_[s].hidden = false;
                hidden_--;
                commit(s);
            }
        sup_prev_.clear();
    }
    void resync() {
        dirty_inst_.assign(base_, 1);
        dirty_tab_.assign(base_, 1);
        all_inst_ = all_tab_ = true;
    }

    /// A kept instance's key and near cells, a slot for it: kNoSlot when the key is stored already, when a stored instance is a near
    /// duplicate (`dedupe`), or when there is no room this frame (limit: most slots live, the rows of this frame)
    uint32_t alloc(uint64_t key, const Near& nr, Kind k, const void* blas, uint32_t limit, bool dedupe) {
        if (index_.count(key) || live_ >= limit) return kNoSlot;
        if (dedupe && near_dup(nr)) return kNoSlot;
        uint32_t s;
        if (!free_.empty()) {
            s = free_.back();
            free_.pop_back();
        } else {
            if (hw_ >= base_) return kNoSlot;
            s = hw_++;
        }
        Meta& m = meta_[s];
        m = Meta{};
        m.kind = k, m.key = key, m.nr = nr, m.blas = blas, m.urgent = true, m.drawn = frame_;
        index_[key] = s;
        near_map_.emplace(near_key(nr, 0, 0, 0), s);
        loose_map_.emplace(loose_key(nr, 0, 0, 0), s);
        by_blas_[blas].push_back(s);
        by_gh_.emplace(nr.gh, s);
        live_++, count_[k]++;
        real_[s] = inactive(real_[s]);
        commit(s);
        mark_tab(s);
        return s;
    }
    void release(uint32_t s) {
        if (s >= meta_.size() || meta_[s].kind == kFree) return;
        Meta& m = meta_[s];
        index_.erase(m.key);
        erase_from(near_map_, near_key(m.nr, 0, 0, 0), s);
        erase_from(loose_map_, loose_key(m.nr, 0, 0, 0), s);
        auto it = by_blas_.find(m.blas);
        if (it != by_blas_.end()) {
            auto& v = it->second;
            v.erase(std::remove(v.begin(), v.end(), s), v.end());
            if (v.empty()) by_blas_.erase(it);
        }
        erase_from(by_gh_, m.nr.gh, s);
        if (m.hidden) hidden_--;
        cls_count_[m.cls] -= m.counted ? 1 : 0;
        live_--, count_[m.kind]--;
        m = Meta{};
        real_[s] = inactive(real_[s]);
        commit(s);
        mark_tab(s);
        free_.push_back(s);
    }
    /// Every slot of a kind goes (a loading screen, another area's batch)
    void release_kind(Kind k) {
        for (uint32_t s = 0; s < hw_; s++)
            if (meta_[s].kind == k) release(s);
    }
    uint32_t find(uint64_t key) const {
        const auto it = index_.find(key);
        return it == index_.end() ? kNoSlot : it->second;
    }

    /// The slot's instance as it is now. `alpha`: it has bits or an exact record (a texture's slot that lives 8 frames: written again often)
    /// and `cls` its class for the status line (0 opaque, 1 cutout, 2 skinned). Written to the GPU's rows only if different
    void put(uint32_t s, const Bytes& in, bool alpha, uint8_t cls) {
        Meta& m = meta_[s];
        real_[s] = in;
        m.alpha = alpha, m.urgent = false, m.written = frame_;
        if (m.counted) cls_count_[m.cls]--;
        m.cls = cls, m.counted = true;
        cls_count_[cls]++;
        commit(s);
        mark_tab(s);
    }
    /// A bottom level's address changed or went: its slots are inactive until they are written again, next frame at the latest
    void bottom_changed(const void* blas, bool gone) {
        const auto it = by_blas_.find(blas);
        if (it == by_blas_.end()) return;
        for (uint32_t s : it->second) {
            meta_[s].urgent = true;
            if (gone) real_[s] = inactive(real_[s]), commit(s);
        }
    }
    bool pinned(const void* blas) const { return by_blas_.count(blas) != 0; }
    /// A geometry's material (the slot of its custom index, a tinted object's) was assigned or changed: its slots are written again at their next look,
    /// which is the next frame's whatever their turn (a slot hidden by a camera draw is looked at when it shows)
    void material_changed(uint64_t geometry_hash) {
        const auto r = by_gh_.equal_range(geometry_hash);
        for (auto it = r.first; it != r.second; ++it) meta_[it->second].urgent = true;
    }

    /// Whether a slot is looked at this frame: every frame when `all`, one in 16 (one in 4 with alpha: the exact test's texture slot lives
    /// 8 frames) by its number otherwise, and at once when its bottom level changed
    bool due(uint32_t s, uint64_t frame, bool all) const {
        const Meta& m = meta_[s];
        return all || m.urgent || (m.alpha ? (s & 3) == (frame & 3) : (s & 15) == (frame & 15));
    }

    /// The remembered models to look at this frame, by key: the ones with no slot yet (`pending`: new, or refused one), the stored ones whose turn it is (every one when `all`),
    /// and, once in 16 frames or when `all`, the dormant. The lists they came from are emptied: the caller says which are still on them (keep_pending, keep_dormant)
    void remembered_work(uint64_t frame, bool all, std::vector<uint64_t>& out) {
        out.clear();
        out.swap(pending);
        for (uint32_t s = 0; s < hw_; s++)
            if (meta_[s].kind == kRemembered && due(s, frame, all)) out.push_back(meta_[s].key);
        if (all || frame % 16 == 0) out.insert(out.end(), dormant.begin(), dormant.end()), dormant.clear();
    }
    /// The static shadow map's casters to look at this frame, by their index in the scene's vector: those with no slot (new, refused, the ground's patches, which are placed each frame)
    /// and the stored ones whose turn it is, in order. `static_known`: the vector's size when the lists were made; `statics_stale`: its indices moved (casters erased, the set let go)
    void statics_work(uint64_t frame, bool all, std::vector<uint32_t>& out) {
        out.clear();
        out.swap(static_pending);
        for (uint32_t s = 0; s < hw_; s++)
            if (meta_[s].kind == kStatic && due(s, frame, all)) out.push_back(meta_[s].aux);
        std::sort(out.begin(), out.end());
    }
    void set_aux(uint32_t s, uint32_t index) { meta_[s].aux = index; }
    uint32_t pins() const { return (uint32_t)by_blas_.size(); }
    /// How many slots hold a bottom level (a bottom level of a model placed twice is held by two)
    uint32_t slots_on(const void* blas) const {
        const auto it = by_blas_.find(blas);
        return it == by_blas_.end() ? 0u : (uint32_t)it->second.size();
    }
    /// The store's tick: frames it has begun (what `drawn` counts)
    uint64_t tick() const { return frame_; }
    uint64_t drawn_at(uint32_t s) const { return meta_[s].drawn; }
    /// The slots of a kind, with the tick each was last drawn at
    void slots_of(Kind k, std::vector<std::pair<uint32_t, uint64_t>>& out) const {
        out.clear();
        for (uint32_t s = 0; s < hw_; s++)
            if (meta_[s].kind == k) out.push_back({s, meta_[s].drawn});
    }
    /// How long ago the oldest slot of a kind was drawn (0: none)
    uint64_t oldest_age(Kind k) const {
        uint64_t oldest = 0;
        for (uint32_t s = 0; s < hw_; s++)
            if (meta_[s].kind == k && frame_ - meta_[s].drawn > oldest) oldest = frame_ - meta_[s].drawn;
        return oldest;
    }
    std::vector<uint32_t> static_pending;
    uint32_t static_known = 0;
    bool statics_stale = true;
    std::vector<uint64_t> pending, dormant;   // (keys of remembered models that have no slot: new ones, and those let go of for the bound)

    /// A candidate kept instance: is a stored one within the near-duplicate test of vk_rt_scene.cpp's near_first
    bool near_dup(const Near& c) const {
        for (int dx = -1; dx <= 1; dx++)
            for (int dy = -1; dy <= 1; dy++)
                for (int dz = -1; dz <= 1; dz++) {
                    if (near_map_.count(near_key(c, dx, dy, dz))) return true;
                    const auto r = loose_map_.equal_range(loose_key(c, dx, dy, dz));
                    for (auto it = r.first; it != r.second; ++it)
                        if (rot_close(meta_[it->second].nr, c)) return true;
                }
        return false;
    }
    /// The stored instances an instance the camera draws now stands for (the key's own, and the near duplicates): they are hidden this
    /// frame, as placed() and near_first leave a kept one out when the frame has placed its place already
    void hide_for(uint64_t key, const Near& o, bool dedupe) {
        if (const uint32_t s = find(key); s != kNoSlot) hide(s);
        if (!dedupe) return;
        for (int dx = -1; dx <= 1; dx++)
            for (int dy = -1; dy <= 1; dy++)
                for (int dz = -1; dz <= 1; dz++) {
                    const auto n = near_map_.equal_range(near_key(o, dx, dy, dz));
                    for (auto it = n.first; it != n.second; ++it) hide(it->second);
                    const auto r = loose_map_.equal_range(loose_key(o, dx, dy, dz));
                    for (auto it = r.first; it != r.second; ++it)
                        if (rot_close(meta_[it->second].nr, o)) hide(it->second);
                }
    }

    /// The rows to write, once: consecutive rows are one run; none when everything is (`all`)
    bool take_inst_runs(std::vector<Run>& out) { return take(dirty_inst_, all_inst_, out); }
    bool take_tab_runs(std::vector<Run>& out) { return take(dirty_tab_, all_tab_, out); }
    /// A table row of the slot has to be written (its table was made new: every row)
    void mark_tab(uint32_t s) {
        if (s < dirty_tab_.size()) dirty_tab_[s] = 1;
    }
    uint32_t class_count(uint8_t c) const { return cls_count_[c]; }
    uint64_t dirty_total() const { return dirty_total_; }
    void clear_dirty_total() { dirty_total_ = 0; }
    /// The status: the slots of each kind and the hidden
    uint64_t frame() const { return frame_; }

private:
    struct Meta {
        Kind kind = kFree;
        uint64_t key = 0;
        Near nr;
        const void* blas = nullptr;
        bool hidden = false, alpha = false, urgent = false, counted = false;
        uint8_t cls = 0;
        uint32_t aux = 0;   // (a static caster's index in the scene's vector of them)
        uint64_t sup_frame = 0, written = 0, drawn = 0;   // (drawn: the store's tick the camera last drew something at its place, or it was made)
    };
    void grow(uint32_t want) {
        const uint32_t old = base_;
        base_ = want;
        meta_.resize(base_), real_.resize(base_), gpu_.resize(base_);
        dirty_inst_.resize(base_, 0), dirty_tab_.resize(base_, 0);
        Bytes unknown;
        unknown.b.fill(0xff);
        for (uint32_t s = old; s < base_; s++) {
            gpu_[s] = unknown;
            real_[s] = inactive(real_[s]);
            commit(s);
            mark_tab(s);
        }
    }
    void commit(uint32_t s) {
        const Bytes want = meta_[s].hidden || meta_[s].kind == kFree ? inactive(real_[s]) : real_[s];
        if (want == gpu_[s]) return;
        gpu_[s] = want;
        if (!dirty_inst_[s]) dirty_total_++;
        dirty_inst_[s] = 1;
    }
    void hide(uint32_t s) {
        Meta& m = meta_[s];
        if (m.sup_frame != frame_) {
            m.sup_frame = frame_;
            sup_now_.push_back(s);
        }
        m.drawn = frame_;   // (the camera draws what stands at its place: in use)
        if (!m.hidden) {
            m.hidden = true;
            hidden_++;
            commit(s);
        }
    }
    static void erase_from(std::unordered_multimap<uint64_t, uint32_t>& map, uint64_t key, uint32_t s) {
        const auto r = map.equal_range(key);
        for (auto it = r.first; it != r.second; ++it)
            if (it->second == s) {
                map.erase(it);
                return;
            }
    }
    static bool take(std::vector<uint8_t>& dirty, bool& all, std::vector<Run>& out) {
        out.clear();
        const bool was_all = all;
        for (uint32_t s = 0; s < dirty.size(); s++) {
            if (!dirty[s]) continue;
            uint32_t e = s;
            while (e + 1 < dirty.size() && dirty[e + 1]) e++;
            out.push_back({s, e});
            s = e;
        }
        std::fill(dirty.begin(), dirty.end(), 0);
        all = false;
        return was_all;
    }

    uint32_t base_ = 0, hw_ = 0, live_ = 0, hidden_ = 0;
    uint32_t count_[3]{};
    uint32_t cls_count_[3]{};
    uint64_t frame_ = 0, frames_ = 0, dirty_total_ = 0;
    std::vector<Meta> meta_;
    std::vector<Bytes> real_, gpu_;
    std::vector<uint8_t> dirty_inst_, dirty_tab_;
    bool all_inst_ = false, all_tab_ = false;
    std::vector<uint32_t> free_, sup_now_, sup_prev_;
    std::unordered_map<uint64_t, uint32_t> index_;
    std::unordered_multimap<uint64_t, uint32_t> near_map_, loose_map_, by_gh_;
    std::unordered_map<const void*, std::vector<uint32_t>> by_blas_;
};

}   // namespace mkwvk::rt::inst
