// (longshot) The texture table's bookkeeping (RX_VK_TEX_TABLE): a draw's plain sampled textures read from an
// update-after-bind descriptor set, an array of the texture pool's slots for each view class, instead of descriptors pushed
// for each draw. The set has `copies` copies. Parts go on filling the copy the part before filled, while the GPU still runs
// that part: an entry no part still running reads may be written under it (the bindings are updated unused while pending),
// one that such a part reads never is. What each entry of each copy holds, and the part it was last filled in, is kept here,
// with no Vulkan (tests/test_tex_table.py):
// - current: the entry holds what a draw would write into it now (the same key), so the draw writes nothing;
// - would_conflict: a part not completed (the one being recorded, or one the GPU may still run) filled the entry with
//   another key, and its draws read it when the GPU runs them (an update-after-bind descriptor is read then, not at the
//   bind): the part ends, and the next one moves to another copy (last_part: the one filled longest ago, its parts waited
//   for when one still runs). An entry filled in a part that completed is only stale: filled again.
// Every entry is allocated with the table: nothing after. The render thread's alone.
// And the table's size, its set's bindings, and what it asks of a card (tex_table_fits: device_policy.h's tex_table).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace mkwvk {

/// The view classes of the table's images, one array of the pool's slots each. Float views (no depth comparison is the
/// table's: those stay per-draw descriptors)
enum class TexClass : uint8_t { Tex1D, Tex1DArray, Tex2D, Tex2DArray, Tex3D, Cube, CubeArray, Count };
constexpr uint32_t kTexClasses = (uint32_t)TexClass::Count;

/// The table's size and its set (vk_draw.cpp makes it; the recompiler reads its arrays at the same bindings). Each view
/// class's array has kTexTableSlots images, at binding (uint32_t)c: a texture pool slot (a handle's low 20 bits) at or past the
/// last samples the last, which holds the dummy view of the class's type (the shader clamps the slot to it). The NVN texture
/// pool measured 33068 descriptors, its highest slot sampled 33023. Then one array of samplers at kTexTableSamplerBinding: a
/// handle's sampler id (its high 12 bits, at most 4095) names two of them, tex_table_sampler_index: the sampler as an image of
/// several levels takes it (the Anisotropic filtering row's anisotropy added), and as an image of one level takes it (not
/// added: sampler_make's one_level), which the shader picks by the view's level count (OpImageQueryLevels). One array, not
/// two bindings: a shader cannot choose between two arrays' samplers (an OpSelect of samplers is not valid Vulkan SPIR-V),
/// only between two indices of one. kTexTableCopies copies of the set, bound at kTexTableSet, after the per-draw set
constexpr uint32_t kTexTableSlots = 40960;
constexpr uint32_t kTexTableSamplers = 4096;
constexpr uint32_t kTexTableCopies = 3;
constexpr uint32_t kTexTableSet = 1;
constexpr uint32_t kTexTableSamplerBinding = kTexClasses;
constexpr uint32_t tex_table_sampler_index(uint32_t id, bool one_level) { return id + (one_level ? kTexTableSamplers : 0u); }
constexpr uint32_t kTexTableImages = kTexClasses * kTexTableSlots;     // (a copy's images)
constexpr uint32_t kTexTableSamplerDescs = 2 * kTexTableSamplers;      // (a copy's samplers: each id's two)
/// The per-draw set beside the table: the update-after-bind limits of a pipeline layout count the descriptors of every set
/// in it (VkPipelineLayoutCreateInfo's valid usage), the per-draw set's with the table's, so each per-stage and per-set limit
/// holds the table and this many more: one dynamic texture array's most (texture_pass.cpp DESCRIPTOR_MAX_COUNT)
constexpr uint32_t kTexTablePerDrawRoom = 1024;

/// What the card has of what the table needs, as create_device reads it (device_policy.h DeviceFacts::tex_caps): Vulkan
/// 1.0's dynamic indexing of sampled image and sampler arrays, Vulkan 1.2's descriptor indexing (runtime arrays, partially
/// bound bindings, sampled images and samplers updated after bind: one feature, descriptorBindingSampledImageUpdateAfterBind,
/// covers both; and updated unused while pending, as parts fill a copy the GPU still reads), and its update-after-bind limits
struct TexTableCaps {
    bool dynamic_indexing = false;                  // (shaderSampledImageArrayDynamicIndexing)
    bool runtime_array = false;                     // (runtimeDescriptorArray)
    bool partially_bound = false;                   // (descriptorBindingPartiallyBound)
    bool sampled_image_update_after_bind = false;   // (descriptorBindingSampledImageUpdateAfterBind)
    bool update_unused_while_pending = false;       // (descriptorBindingUpdateUnusedWhilePending)
    uint32_t stage_images = 0, set_images = 0;      // (maxPerStageDescriptor- and maxDescriptorSetUpdateAfterBindSampledImages)
    uint32_t stage_samplers = 0, set_samplers = 0;  // (maxPerStageDescriptor- and maxDescriptorSetUpdateAfterBindSamplers)
    uint32_t stage_resources = 0;                   // (maxPerStageUpdateAfterBindResources)
    uint32_t all_pools = 0;                         // (maxUpdateAfterBindDescriptorsInAllPools)
};

/// Whether a card with these caps holds the table: every feature, each per-stage and per-set limit at least a copy's
/// descriptors and the per-draw set's room, and the pools' limit every copy's. When not, why (n bytes; none when null) names
/// the first feature it lacks or limit it falls under, with the card's value, for the log
inline bool tex_table_fits(const TexTableCaps& c, char* why = nullptr, size_t n = 0) {
    const char* const lacks = !c.dynamic_indexing                  ? "shaderSampledImageArrayDynamicIndexing"
                              : !c.runtime_array                   ? "runtimeDescriptorArray"
                              : !c.partially_bound                 ? "descriptorBindingPartiallyBound"
                              : !c.sampled_image_update_after_bind ? "descriptorBindingSampledImageUpdateAfterBind"
                              : !c.update_unused_while_pending     ? "descriptorBindingUpdateUnusedWhilePending"
                                                                   : nullptr;
    if (lacks) {
        if (why) std::snprintf(why, n, "no %s", lacks);
        return false;
    }
    const struct {
        const char* name;
        uint32_t have, least;
    } limits[] = {
        {"maxPerStageDescriptorUpdateAfterBindSampledImages", c.stage_images, kTexTableImages + kTexTablePerDrawRoom},
        {"maxDescriptorSetUpdateAfterBindSampledImages", c.set_images, kTexTableImages + kTexTablePerDrawRoom},
        {"maxPerStageDescriptorUpdateAfterBindSamplers", c.stage_samplers, kTexTableSamplerDescs + kTexTablePerDrawRoom},
        {"maxDescriptorSetUpdateAfterBindSamplers", c.set_samplers, kTexTableSamplerDescs + kTexTablePerDrawRoom},
        {"maxPerStageUpdateAfterBindResources", c.stage_resources, kTexTableImages + kTexTableSamplerDescs + kTexTablePerDrawRoom},
        {"maxUpdateAfterBindDescriptorsInAllPools", c.all_pools, kTexTableCopies * (kTexTableImages + kTexTableSamplerDescs)},
    };
    for (const auto& l : limits)
        if (l.have < l.least) {
            if (why) std::snprintf(why, n, "%s is %u, under %u", l.name, (unsigned)l.have, (unsigned)l.least);
            return false;
        }
    if (why && n) why[0] = 0;
    return true;
}

/// What an entry was filled from: words that change whenever what it would hold may (a texture slot's version, the
/// generations its view was resolved at). Each entry keeps its own: the same key, the same descriptor
struct TexEntryKey {
    uint64_t slot_version, destroy_gen, pack_gen;
    bool operator==(const TexEntryKey&) const = default;
};

/// The image layouts an image entry is written with (folded into its key): GENERAL (colour views, and a depth image the draw
/// also writes as its depth target), or depth read-only (a depth image sampled while no draw writes it)
constexpr uint32_t kTexLayoutGeneral = 0, kTexLayoutDepthRead = 1;
/// An image entry's key as the draw path writes it: the view a slot resolved to, by the slot's version, the destroy generation
/// it was resolved at (another texture's going does not move it) and the pack generation, with the layout it is written with
/// in the third word's bits 1-2; bit 0 is the dummy's
constexpr TexEntryKey tex_entry_key(uint32_t version, uint64_t resolved_gen, uint64_t pack_gen, uint32_t layout) {
    return {version, resolved_gen, pack_gen << 3 | (uint64_t)(layout & 3) << 1};
}
/// The class's dummy (no texture at the handle, or handle 0): one key whatever the slot, version or generations, as the dummy's
/// view is the class's own and written with GENERAL
constexpr TexEntryKey kTexDummyKey{0, 0, 1};
/// A sampler id's key: both samplers it names (their handles' bits: an image of several levels', an image of one level's) and
/// the samplers' retirement generation when its part was handed the table (a retired sampler is destroyed only once the GPU is
/// past the recordings made so far, so within a part one handle is one sampler; across parts its handle may come back as
/// another's). Both are written whatever the draw's images: only a registration that changes the id's sampler is another key
constexpr TexEntryKey tex_sampler_key(uint64_t plain, uint64_t one_level, uint64_t retired_gen) { return {plain, one_level, retired_gen}; }

/// The draw path's counts, cumulative (vk_draw.cpp tex_table_stats, logged by the part line a frame): entries written, views
/// resolved, entries written over in a part that could not end, waits for a part still running (a copy moved to, or an
/// entry written over) and their time, parts ended by an image or a sampler entry
enum TexTableStat : int {
    kTexStatImages, kTexStatSamplers, kTexStatResolves, kTexStatForced, kTexStatWaits, kTexStatWaitNs,
    kTexStatImageEnds, kTexStatSamplerEnds, kTexStats
};

/// The copies' entries: `slots` x kTexClasses each, each with its own key and the part it was last filled in. Parts are
/// numbered upward and complete in order
class TexTable {
public:
    TexTable(uint32_t slots, uint32_t copies) : slots_(slots), entries_((size_t)copies * slots * kTexClasses), last_(copies, 0) {}

    /// The entry holds what k says
    bool current(uint32_t copy, uint32_t slot, TexClass c, const TexEntryKey& k) const {
        const Entry& e = entries_[index(copy, slot, c)];
        return e.part != kNoPart && e.key == k;
    }

    /// A part after completed_part (the newest part whose fence passed) filled the entry with a key other than k: that part's
    /// draws read it, whether it is the one being recorded or one the GPU may still run
    bool would_conflict(uint32_t copy, uint32_t slot, TexClass c, const TexEntryKey& k, uint64_t completed_part) const {
        const Entry& e = entries_[index(copy, slot, c)];
        return e.part != kNoPart && e.part > completed_part && e.key != k;
    }

    /// The part the entry was last filled in (0: never)
    uint64_t entry_part(uint32_t copy, uint32_t slot, TexClass c) const {
        const Entry& e = entries_[index(copy, slot, c)];
        return e.part == kNoPart ? 0 : e.part;
    }

    /// The entry was written with k's descriptor, or found holding it, in `part`: its draws read it from then on
    void fill(uint32_t copy, uint32_t slot, TexClass c, const TexEntryKey& k, uint64_t part) {
        entries_[index(copy, slot, c)] = {k, part};
        if (part > last_[copy]) last_[copy] = part;
    }

    /// The newest part that filled an entry of the copy (0: none): once it completed, no part still running reads the copy
    uint64_t last_part(uint32_t copy) const { return last_[copy]; }

private:
    static constexpr uint64_t kNoPart = ~0ull;

    // (32 bytes an entry: its key whole, as the entries of one part each have their own, and the part it was last filled
    // in, kNoPart while never filled)
    struct Entry {
        TexEntryKey key{};
        uint64_t part = kNoPart;
    };
    static_assert(sizeof(Entry) == 32);

    size_t index(uint32_t copy, uint32_t slot, TexClass c) const { return ((size_t)copy * slots_ + slot) * kTexClasses + (size_t)c; }

    uint32_t slots_;
    std::vector<Entry> entries_;
    std::vector<uint64_t> last_;
};

}  // namespace mkwvk
