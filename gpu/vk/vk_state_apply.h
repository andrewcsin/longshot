// (longshot) The replay's pure state ops applied to NvnState (vk_state.h): what each NOP_* record that reads only its payload
// and the state does to it, in one place, so that the replay's cases (vk_replay.cpp), the engine API and the differential
// harness leave the same state, generations included: bind_gen and a stage's tex_gen / ssbo_gen / uniform generation move
// only when a binding changes, rt_serial at each target change. No Vulkan, no guest memory, no stream: the records that
// read those (UPDATE_UB, events, counters, waits, calls, copies, draws, dispatches, RENDER_COND) stay in replay().
// tests/test_state_apply.py runs it alone.
#pragma once

#include <cstdint>
#include <cstring>

#include "engine_api.h"
#include "vk_state.h"

namespace mkwvk {

/// A stage's uniform buffers' generations, beside NvnState (vk_replay.cpp: each queue's state has its own): what bind_gen was
/// when a stage's uniform buffers last changed
uint64_t* ubo_gen_for(const NvnState& s);

/// payload's copy of a payload shorter than its type, rare: a function of its own, so that the compiler can't merge it with the
/// copy at the type's size into one call of memcpy with a chosen size (clang 23 does, at -O2)
[[gnu::noinline, gnu::cold]] inline void payload_short(void* v, const uint8_t* a, uint32_t bytes) { std::memcpy(v, a, bytes); }

/// A record's payload (`bytes` after its op header at a) as T: what the host wrote, the rest of T zero when it wrote less (a
/// record of n entries of a longer array: RECN)
template <class T>
T payload(const uint8_t* a, uint32_t bytes) {
    // (a payload at least as long as T, nearly every one, is copied at T's size: a copy the compiler makes inline. A variable size
    // was a call of the C library's memcpy for every op replayed, a few percent of the Steam Deck's render thread, where it shows
    // as __memmove_avx_unaligned_erms)
    T v{};
    if (bytes >= sizeof v) [[likely]]
        std::memcpy(&v, a, sizeof v);
    else
        payload_short(&v, a, bytes);
    return v;
}

void op_apply_set_rt(NvnState& s, const nvn_p_set_rt& p);                  // NOP_SET_RT
void op_apply_viewports(NvnState& s, const nvn_p_viewports& p);            // NOP_VIEWPORTS
void op_apply_scissor(NvnState& s, const nvn_p_scissor& p);                // NOP_SCISSOR
void op_apply_depth_range(NvnState& s, const nvn_p_depth_range& p);        // NOP_DEPTH_RANGE
void op_apply_bind_program(NvnState& s, const nvn_p_bind_program& p);      // NOP_BIND_PROGRAM
void op_apply_bind_state(NvnState& s, const nvn_p_bind_state& p);          // NOP_BIND_STATE
void op_apply_vattr(NvnState& s, const nvn_p_bind_vattr& p);               // NOP_BIND_VATTR
void op_apply_vstream(NvnState& s, const nvn_p_bind_vstream& p);           // NOP_BIND_VSTREAM
void op_apply_vbuf(NvnState& s, const nvn_p_bind_vbuf& p);                 // NOP_BIND_VBUF
void op_apply_bind_bufs(NvnState& s, const nvn_p_bind_bufs& p);            // NOP_BIND_BUFS (deferred ranges, as at the submit)
void op_apply_bind_buf(NvnState& s, bool ssbo, const nvn_p_bind_buf& p);   // NOP_BIND_UBO, NOP_BIND_SSBO
/// NOP_BIND_TEX, NOP_BIND_SAMP or NOP_BIND_IMG (`op`): the handles into the stage's textures, samplers or images
void op_apply_bind_handles(NvnState& s, uint32_t op, const nvn_p_bind_handles& p);

/// n buffer ranges bound to a stage's uniform (kind MKWVK_ENG_UNIFORM) or storage (MKWVK_ENG_STORAGE) slots from first, as
/// NOP_BIND_UBO, NOP_BIND_SSBO and NOP_BIND_BUFS bind them (their bodies): a slot below 0 or past 15, a stage outside 0-7 or
/// another kind binds nothing. ubo_gen: the state's uniform generations (an engine list's own); null: ubo_gen_for(s), asked
/// only when a uniform binding changes
void apply_bind_buffers(NvnState& s, uint32_t kind, int32_t stage, int32_t first, int32_t n, const MkwVkEngRange* r,
                        uint64_t* ubo_gen = nullptr);
/// n handles bound to a stage's textures (MKWVK_ENG_TEXTURE), images (MKWVK_ENG_IMAGE) or samplers (MKWVK_ENG_SAMPLER) from
/// first, as NOP_BIND_TEX, NOP_BIND_IMG and NOP_BIND_SAMP bind them (their body): the slots up to the kind's length (128, images
/// 32); a first below 0, a stage outside 0-7 or another kind binds nothing
void apply_bind_handles(NvnState& s, uint32_t kind, int32_t stage, int32_t first, int32_t n, const uint64_t* h);

void op_apply_stencil(NvnState& s, const nvn_p_stencil& p);                // NOP_STENCIL
void op_apply_poly_offset(NvnState& s, const nvn_p_poly_offset& p);        // NOP_POLY_OFFSET
void op_apply_blend_color(NvnState& s, const nvn_p_blend_color& p);        // NOP_BLEND_COLOR
void op_apply_restart(NvnState& s, const nvn_p_restart& p);                // NOP_PRIMITIVE_RESTART
void op_apply_depth_clamp(NvnState& s, const nvn_p_flag& p);               // NOP_DEPTH_CLAMP
void op_apply_raster_discard(NvnState& s, const nvn_p_flag& p);            // NOP_RASTER_DISCARD
void op_apply_render_enable(NvnState& s, const nvn_p_flag& p);             // NOP_RENDER_ENABLE
void op_apply_set_pool(NvnState& s);                                       // NOP_SET_TEX_POOL, NOP_SET_SAMP_POOL
void op_apply_copy_stride(NvnState& s, const nvn_p_copy_stride& p);        // NOP_COPY_STRIDE
/// NOP_PUSH_CONST: `data` the `avail` bytes after the payload's header
void op_apply_push_const(NvnState& s, const nvn_p_push_const& p, const uint8_t* data, uint32_t avail);

/// One record (its op, and the `avail` bytes after its op header at a) applied to s as the replay applies it, when it is one
/// of the state ops above: true; false for every other op, a corrupt one with high bits set too (s untouched)
bool op_apply(NvnState& s, uint32_t op, const uint8_t* a, uint32_t avail);

#ifndef VK_DEFINE_HANDLE
typedef struct VkCommandBuffer_T* VkCommandBuffer;
#endif
void end_pass(VkCommandBuffer cmd);
void full_barrier(VkCommandBuffer cmd, const char* why);
/// Maps NVN barrier bits (nvnCommandBufferBarrier) as the replay's NOP_BARRIER does: a full barrier outside any render pass
uint32_t barrier_flags_map(uint32_t flags);
inline void barrier_for(uint32_t flags, VkCommandBuffer cmd) {
    if (barrier_flags_map(flags)) {
        end_pass(cmd);
        full_barrier(cmd, "barrier (the game's nvnCommandBufferBarrier)");
    }
}

} // namespace mkwvk
