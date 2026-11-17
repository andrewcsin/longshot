// (longshot) A compute program's workgroups split in z, for one experiment: RX_VK_WG_SPLIT (gpu/vk/switches.def).
//
// Why: Mesa 26.x's ACO trades waves for registers (aco_scheduler.cpp schedule_program) and then rounds the waves to whole
// workgroups (aco_live_var_analysis.cpp max_suitable_waves). The ground fog's lighting pass 27ee9883 runs 512-invocation
// workgroups, 16 wave32 waves, 4 per SIMD: on the Steam Deck's RADV (steamos-26.05) its target of ~10 waves rounds to 8 and its
// registers fill to 128. The same program as 8x8x4 groups, twice as many in z, compiles to 80 registers and 12 waves.
//
// rewrite() turns a module's 8x8x8 into 8x8x(8/k) and gives the shader the IDs it had: WorkgroupId.z / k, and
// LocalInvocationId.z + (WorkgroupId.z % k) * (Z / k). The dispatch launches z * k groups (vk_draw.cpp dispatch, direct
// dispatches only). That is the same program only where no invocation meets one outside its new group, so rewrite() refuses,
// and leaves the module as it is, unless it can show that from the module itself (unreachable functions aside):
//   - no barrier or memory barrier wider than a subgroup, no group operation wider than a subgroup;
//   - workgroup (shared) memory read and written only as 32-bit words at word index S*(x + X*y + X*Y*z) + c, 0 <= c < S, one
//     S per variable: each invocation its own S words (S*X*Y*Z of them fit the array, and no index can wrap); no atomics on it,
//     no other use of a pointer into it. The index is followed through integer adds, subtracts, multiplies and left shifts by
//     constants, with every coefficient kept within 2^31 (a larger one, even one a later step cancels, is refused), and through
//     phis whose incoming values are all the same index (a loop's back edge to the phi itself included); a phi whose incoming
//     values differ, or change around a loop, is refused;
//   - LocalInvocationId and WorkgroupId read only whole (an OpLoad of the vector), no other ID built-in at all
//     (LocalInvocationIndex, GlobalInvocationId, NumWorkgroups, WorkgroupSize, SubgroupId, NumSubgroups);
//   - the size given by LocalSize (not by ids), Z % k == 0, and X*Y a multiple of 32.
// Lanes: a subgroup's lanes are not tied to the local IDs in Vulkan, and a program may depend on which invocations share a
// wave (27ee9883 reads the first active lane's local z by ballot and shuffle: NVN's sign that z is the same in a warp). The
// split keeps that only where each wave32 sits inside one 64-invocation z plane, as the 8x8x8 pipeline already relies on: the
// renderer splits only on RADV Van Gogh, where a game-free probe showed it for both shapes (Longshot-runs lane_probe), with the
// compute stage pinned to 32 lanes. Plain code with no Vulkan calls: tests/test_wg_split.py compiles it alone.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mkwvk::wgsplit {

/// What rewrite() found of the module
struct Shape {
    uint32_t x = 0, y = 0, z = 0;     // (its LocalSize, before the split)
    uint32_t slot_words = 0;          // (S of its shared memory: 0 when it has none)
    uint32_t shared_accesses = 0;     // (its shared memory's word accesses that were checked)
    uint32_t loads_remapped = 0;      // (OpLoads of WorkgroupId and LocalInvocationId given the split's IDs)
};

/// (tests/test_wg_split.py only: a remap made wrong on purpose, which the test must catch)
enum class Mutation { none, no_local_remap, no_group_divide, no_local_offset };

/// The module split k ways in z, into out. false: refused (why says what), out untouched
bool rewrite(const uint32_t* words, size_t count, uint32_t k, std::vector<uint32_t>& out, std::string& why,
             Shape* shape = nullptr, Mutation mutation = Mutation::none);

/// The k for a workgroup of x*y*z invocations: the smallest power of two that brings it to 256 or fewer and divides z (1: none)
uint32_t split_for(uint32_t x, uint32_t y, uint32_t z);

/// A dispatch's grid: split (x, y, z*k) on the split pipeline only when it is ready, the dispatch is direct, z > 0 and z*k fits
/// the device's limit; else today's pipeline and grid
struct Grid {
    bool split = false;
    uint32_t x = 0, y = 0, z = 0;
};
Grid pick(bool ready, bool indirect, uint32_t x, uint32_t y, uint32_t z, uint32_t k, uint32_t max_z);

/// Whether RX_VK_WG_SPLIT's value lists the program: unset, empty or "0" none, "1" kDefaultKey, else comma-separated key
/// prefixes in hex
constexpr uint64_t kDefaultKey = 0x27ee9883e2a20323ull;   // (the ground fog's lighting pass)
bool listed(uint64_t key, const char* value);

/// One program variant's split pipeline (vk_draw.cpp keeps one per key, variant and layout). k is set when the slot is made
/// and never written again; the pipeline is published once, before the state says ready, and read only after it does.
/// H: the pipeline's handle (VkPipeline in the renderer; any pointer in the test)
template <class H> struct Slot {
    explicit Slot(uint32_t k_) : k(k_) {}
    const uint32_t k;
    std::atomic<int> state{0};   // (0 not asked, 1 being made, 2 made, 3 declined)
    std::atomic<H> pipe{H{}};
    /// true for the one caller that is to make it (0 -> 1); false once asked, made or declined
    bool claim() {
        int expected = 0;
        return state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel);
    }
    void publish(H h) {
        pipe.store(h, std::memory_order_relaxed);
        state.store(2, std::memory_order_release);
    }
    void decline() { state.store(3, std::memory_order_release); }
    /// the pipeline once made, else none
    H ready() const { return state.load(std::memory_order_acquire) == 2 ? pipe.load(std::memory_order_relaxed) : H{}; }
};

/// A dispatch's pipeline and z: the split one only when its slot is ready and pick() splits; else none (today's)
template <class H> struct Choice {
    H pipe{};
    uint32_t z = 0;
};
template <class H> Choice<H> choose(const Slot<H>* slot, bool indirect, uint32_t x, uint32_t y, uint32_t z, uint32_t max_z) {
    if (!slot) return {};
    const H h = slot->ready();
    if (!h) return {};
    const Grid g = pick(true, indirect, x, y, z, slot->k, max_z);
    if (!g.split) return {};
    return {h, g.z};
}
/// What the dispatch binds: the split pipeline, else the optimized one once made, else the program's own
template <class H> H bound(H split, H optimized, H own) {
    return split ? split : optimized ? optimized : own;
}

/// Where a program's SPIR-V is in the cache's file (vk_progcache.cpp program_cache_code): the place a program read without its
/// code keeps (its module never made, as a pipeline found by its module's identifier leaves it), else its stage's in a record
/// read whole; words 0: no place (translated this run, or compressed: the split is declined until a later run)
struct Place {
    int64_t at = 0;
    uint64_t words = 0;
};
inline Place code_place(int64_t program_at, uint64_t program_words, int64_t stage_at, uint64_t stage_words) {
    if (program_words) return {program_at, program_words};
    if (stage_words) return {stage_at, stage_words};
    return {};
}

}   // namespace mkwvk::wgsplit
