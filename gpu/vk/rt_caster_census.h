// The casters' census (docs/ray-tracing.md, "The casters' census"; RX_VK_RT_CASTER_CENSUS=1): the top level holds some objects twice for the sun's ray, as the camera's pre-pass draws them and
// as the game draws them into its shadow maps (another level of detail, a merged shell). This says how many of each kind of caster have a camera instance that is the same object, and
// by what they can be told to be: the same object block (the address of the draw's object uniform block, the game's own identity of an object, if the shadow passes bind the
// block the pre-pass binds), the same world matrix with another geometry (a level of detail of one model), or none. No behaviour: nothing here changes an instance. Nothing of Vulkan here
// (tests/test_rt_caster_census.cpp builds it).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace mkwvk::rt::casters {

/// Where a caster came from
enum Source : uint8_t {
    kCascadeDraw = 0,    // (a draw into one of the sun's cascades this frame, a vertex-buffer model)
    kCascadeCards,       // (a cascade's mesh-shader draw whose triangles are cards: one bottom level a draw, no object, identity transform)
    kCascadeSolidMesh,   // (a cascade's mesh-shader draw that is solid geometry: trunks)
    kStaticMap,          // (the static shadow map's casters, kept for the area)
    kRemembered,         // (a camera model the camera stopped drawing)
    kSources
};
inline const char* source_name(uint8_t s) {
    static const char* const names[kSources] = {"this frame's cascade draws", "the cascades' mesh cards", "the cascades' solid mesh draws", "the static shadow map", "remembered camera models"};
    return s < kSources ? names[s] : "?";
}
inline char source_letter(uint8_t s) { return s == kCascadeDraw ? 'c' : s == kCascadeCards ? 'k' : s == kCascadeSolidMesh ? 'm' : s == kStaticMap ? 's' : s == kRemembered ? 'r' : '?'; }

/// What a caster shares with the camera's instances
enum Share : uint8_t { kBlock = 0, kMatrix, kNone, kShares };
inline const char* share_name(uint8_t s) { return s == kBlock ? "the object block" : s == kMatrix ? "the world matrix, another geometry" : "none"; }

/// What an instance is made from, for the comparison
struct Item {
    uint64_t object = 0, geometry = 0;   // (the object block's address, 0 none; the geometry's hash)
    float m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    uint32_t tris = 0;
    uint32_t mask = 0;
    uint64_t program = 0;
};

inline bool identity_matrix(const float* m) {
    static const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int i = 0; i < 12; i++)
        if (std::fabs(m[i] - id[i]) > 0.01f) return false;
    return true;
}
inline bool same_matrix(const float* a, const float* b) {
    for (int i = 0; i < 12; i++) {
        const bool place = i % 4 == 3;
        if (std::fabs(a[i] - b[i]) > (place ? 0.05f : 0.02f)) return false;
    }
    return true;
}
inline uint64_t cell_key(const float* m, int dx, int dy, int dz) {
    const int64_t c[3] = {static_cast<int64_t>(std::floor(static_cast<double>(m[3]) / 0.1)) + dx, static_cast<int64_t>(std::floor(static_cast<double>(m[7]) / 0.1)) + dy,
                          static_cast<int64_t>(std::floor(static_cast<double>(m[11]) / 0.1)) + dz};
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (const int64_t v : c) h = (h ^ static_cast<uint64_t>(v)) * 0xff51afd7ed558ccdull, h ^= h >> 29;
    return h;
}

/// The camera's instances of a frame, found by object block and by world matrix
class Index {
public:
    void clear() { items_.clear(), by_object_.clear(), by_cell_.clear(); }
    void add(const Item& it) {
        const uint32_t at = static_cast<uint32_t>(items_.size());
        items_.push_back(it);
        if (it.object) by_object_[it.object].push_back(at);
        if (!identity_matrix(it.m)) by_cell_[cell_key(it.m, 0, 0, 0)].push_back(at);
    }
    size_t size() const { return items_.size(); }
    /// The camera instances that are the caster's object by the block (any geometry but its own: the same geometry at the same place was placed once already) and by the matrix
    void twins(const Item& c, std::vector<const Item*>* by_block, std::vector<const Item*>* by_matrix) const {
        if (by_block) by_block->clear();
        if (by_matrix) by_matrix->clear();
        if (c.object) {
            if (const auto it = by_object_.find(c.object); it != by_object_.end() && by_block)
                for (const uint32_t i : it->second) by_block->push_back(&items_[i]);
        }
        if (by_matrix && !identity_matrix(c.m))
            for (int dx = -1; dx <= 1; dx++)
                for (int dy = -1; dy <= 1; dy++)
                    for (int dz = -1; dz <= 1; dz++)
                        if (const auto it = by_cell_.find(cell_key(c.m, dx, dy, dz)); it != by_cell_.end())
                            for (const uint32_t i : it->second)
                                if (items_[i].geometry != c.geometry && same_matrix(items_[i].m, c.m)) by_matrix->push_back(&items_[i]);
    }
    Share classify(const Item& c) const {
        std::vector<const Item*> block, matrix;
        twins(c, &block, &matrix);
        return !block.empty() ? kBlock : !matrix.empty() ? kMatrix : kNone;
    }

private:
    std::vector<Item> items_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> by_object_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> by_cell_;
};

/// The static shadow map's casters (the ones drawn while an area loads and kept for the area), whether placed or not: the very geometry the camera's lit pass draws (a bottom level the
/// pre-pass has drawn: `shown`), at the place the camera has drawn it (the remembered set has it) or elsewhere, or another geometry (a shadow-only stand-in, another level of detail)
enum StaticKind : uint8_t { kSamePlace = 0, kOtherPlace, kOtherGeo, kStaticKinds };
inline const char* static_kind_name(uint8_t k) {
    static const char* const names[kStaticKinds] = {"the camera's own geometry, at a place the camera has drawn it", "the camera's own geometry, at a place the camera has not drawn it",
                                                    "another geometry (a stand-in, another level of detail)"};
    return k < kStaticKinds ? names[k] : "?";
}
struct StaticSplit {
    uint64_t n[kStaticKinds] = {}, tris[kStaticKinds] = {}, with_material[kStaticKinds] = {}, with_cut[kStaticKinds] = {};
    uint64_t camera_models = 0, camera_missing_place = 0, camera_missing_geometry = 0;   // (the camera's static models: the remembered set; those whose geometry at that place / whose geometry is not among the static map's)
    uint64_t frames = 0;
};

/// The census's sums over the frames collected: instances and triangles by source and share; the casters of a source whose mask is 0x80 (a caster: the sun's ray takes it) and the ones
/// that are 0x40 only (a blocker: the geometry the camera never drew, which the path mode's sun mask 0x9f does not take); the identity matrices (no object to tell); the cards' and
/// trunks' draws, which have no object block or matrix at all (counted as none, and apart)
struct Tally {
    uint64_t frames = 0, camera_instances = 0, camera_tris = 0;
    uint64_t n[kSources][kShares] = {}, tris[kSources][kShares] = {};
    uint64_t caster_n[kSources] = {}, blocker_n[kSources] = {}, identity_n[kSources] = {};
    uint64_t caster_tris[kSources] = {}, blocker_tris[kSources] = {};
    StaticSplit statics;
    void add(Source s, Share sh, const Item& c) {
        n[s][sh]++, tris[s][sh] += c.tris;
        if (c.mask & 0x80u) caster_n[s]++, caster_tris[s] += c.tris;
        else if (c.mask & 0x40u) blocker_n[s]++, blocker_tris[s] += c.tris;
        if (identity_matrix(c.m)) identity_n[s]++;
    }
};

}  // namespace mkwvk::rt::casters
