#pragma once
// Per-thread O(1) generation guards and target-signature helper for dynamic_state() and
// vertex-stream binding in vk_draw.cpp, bumped at every relevant NvnState mutation in
// vk_replay.cpp (RX_VK_DRAW_DYN_LEAN).
// All thread_locals here are trivial POD types (no ctors/dtors; checked by test_tls_objects.py) and constinit, as
// docs/dev/standards.md asks of inline thread_locals read from several translation units (COFF ThinLTO: test_thinlto_tls.py).

#include <cstdint>

namespace mkwvk::draw_dyn_lean {

// Bumped on every mutation of any NvnState field read by dyn_pack(), on queue state switch,
// and at draw_begin_recording(). 0 is reserved as invalid in cached keys.
inline constinit thread_local uint64_t tl_dyn_state_gen = 1;

// Bumped on every mutation of s.vbuf[] or s.vstream[], on queue state switch,
// and at draw_begin_recording(). 0 is reserved as invalid in cached keys.
inline constinit thread_local uint64_t tl_vbuf_state_gen = 1;

// Per-recording mode synced in draw_begin_recording() via host->ab_value("RX_VK_DRAW_DYN_LEAN", env):
//   0 = legacy (always run dyn_pack/dyn_same and vertex_set_same)
//   1 = O(1) generation-guarded fast-skip (default)
//   2 = check (always run legacy path and verify 1:1 parity whenever the O(1) key matches)
inline constinit thread_local int tl_mode = 1;

struct CheckStats {
    uint64_t dyn_checks;
    uint64_t dyn_hits;
    uint64_t dyn_mismatches;
    uint64_t vbuf_checks;
    uint64_t vbuf_hits;
    uint64_t vbuf_mismatches;
};
inline constinit thread_local CheckStats tl_check_stats{};

[[gnu::always_inline]] inline void bump_dyn() noexcept { tl_dyn_state_gen++; }
[[gnu::always_inline]] inline void bump_vbuf() noexcept { tl_vbuf_state_gen++; }
[[gnu::always_inline]] inline void bump_all() noexcept {
    tl_dyn_state_gen++;
    tl_vbuf_state_gen++;
}

[[gnu::always_inline]] inline uint64_t mix64(uint64_t h, uint64_t v) noexcept {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

// Digest of all Targets fields read by dyn_pack() and dynamic_state() when !dump_on().
// Non-zero on return (0 is reserved as invalid).
template <class FormatT>
[[gnu::always_inline]] inline uint64_t targets_dyn_sig(uint32_t width, uint32_t height, int n, bool depth,
                                                         uint32_t depth_format,
                                                         const FormatT (&color_format)[8]) noexcept {
    uint64_t h = ((uint64_t)width << 32) | (uint64_t)height;
    h = mix64(h, ((uint64_t)(uint32_t)n << 33) | ((depth ? 1ull : 0ull) << 32) | (uint64_t)depth_format);
    for (int i = 0; i < 8; i += 2) {
        const uint64_t pair = (uint64_t)(uint32_t)color_format[i] | ((uint64_t)(uint32_t)color_format[i + 1] << 32);
        h = mix64(h, pair);
    }
    return h ? h : 1ull;
}

} // namespace mkwvk::draw_dyn_lean
