// (longshot) The replay's pure state ops applied to NvnState: see vk_state_apply.h.
#include "vk_state_apply.h"

#include <algorithm>

namespace mkwvk {
namespace {

/// The handles already stored, so a rebind of the same ones does not rebuild descriptors
bool handles_unchanged(const uint64_t* have, const uint64_t* next, int n) {
    if (n < 0) return false;
    for (int i = 0; i < n; i++)
        if (have[i] != next[i]) return false;
    return true;
}
/// A uniform or storage binding already stored
bool buf_unchanged(int32_t stage, int32_t index, uint64_t addr, uint64_t size, int32_t nstage, int32_t nindex,
                   uint64_t naddr, uint64_t nsize) {
    return stage == nstage && index == nindex && addr == naddr && size == nsize;
}

/// The ranges' body, NOP_BIND_UBO's, NOP_BIND_SSBO's, NOP_BIND_BUFS's and the engine's bind_buffers: R is a record's range or
/// the engine API's, both {address, size}. ubo_gen null: ubo_gen_for(s), asked only when a uniform binding changes
template <class R>
void bind_ranges(NvnState& s, bool ssbo, int32_t stage, int32_t first, int32_t n, const R* r, uint64_t* ubo_gen) {
    if (stage < 0 || stage >= kNvnStages) return;
    // (the entries whose slot is below 0 bind nothing, nor any whose slot is 16 or more: the loop starts at slot 0, ends at 16)
    for (int64_t i = std::max<int64_t>(0, -(int64_t)first); i < n; i++) {
        const int64_t index = first + i;
        if (index >= 16) break;
        nvn_p_bind_buf& u = (ssbo ? s.ssbo : s.ubo)[stage][index];
        if (!buf_unchanged(u.stage, u.index, u.addr, u.size, stage, (int32_t)index, r[i].address, r[i].size)) {
            s.bind_gen++;
            if (ssbo) s.ssbo_gen[stage] = s.bind_gen;
            else (ubo_gen ? ubo_gen : ubo_gen_for(s))[stage] = s.bind_gen;
        }
        u.stage = stage, u.index = (int32_t)index, u.addr = r[i].address, u.size = r[i].size;
    }
}

} // namespace

void op_apply_set_rt(NvnState& s, const nvn_p_set_rt& p) { s.rt = p, s.rt_serial++; }

void op_apply_viewports(NvnState& s, const nvn_p_viewports& p) {
    for (int i = 0; i < p.n && p.first + i < 16; i++) std::memcpy(s.viewport[p.first + i], p.v[i], 16);
}

void op_apply_scissor(NvnState& s, const nvn_p_scissor& p) {
    s.scissor[0] = p.x, s.scissor[1] = p.y, s.scissor[2] = p.w, s.scissor[3] = p.h;
}

void op_apply_depth_range(NvnState& s, const nvn_p_depth_range& p) { s.depth_near = p.n, s.depth_far = p.f; }

void op_apply_bind_program(NvnState& s, const nvn_p_bind_program& p) {
    // (the same program bound again: its descriptors already stand)
    const bool same = p.prog && s.has_prog ? std::memcmp(&s.prog, p.prog, sizeof s.prog) == 0 : !p.prog && !s.has_prog;
    if (!same) s.bind_gen++;
    if (p.prog) s.prog = *p.prog;
    s.has_prog = p.prog != nullptr && p.prog->nstage > 0;
}

void op_apply_bind_state(NvnState& s, const nvn_p_bind_state& p) {
    switch (p.kind) {
    case 0: {
        nvn_blend_st st;
        std::memcpy(&st, p.bytes, sizeof st);
        s.blend[st.target & 7] = st;
        break;
    }
    case 1: std::memcpy(&s.color, p.bytes, sizeof s.color); break;
    case 2: std::memcpy(&s.chmask, p.bytes, sizeof s.chmask); break;
    case 3: std::memcpy(&s.ms, p.bytes, sizeof s.ms); break;
    case 4: std::memcpy(&s.poly, p.bytes, sizeof s.poly); break;
    case 5: std::memcpy(&s.ds, p.bytes, sizeof s.ds); break;
    default: break;
    }
}

void op_apply_vattr(NvnState& s, const nvn_p_bind_vattr& p) {
    std::memset(s.vattr, 0, sizeof s.vattr);
    for (int i = 0; i < p.n && i < 16; i++) s.vattr[i] = p.st[i];
    s.nvattr = std::min(p.n, 16);
}

void op_apply_vstream(NvnState& s, const nvn_p_bind_vstream& p) {
    for (int i = 0; i < p.n && i < 16; i++) s.vstream[i] = p.st[i];
}

void op_apply_vbuf(NvnState& s, const nvn_p_bind_vbuf& p) {
    for (int i = 0; i < p.n && p.first + i < 16; i++) s.vbuf[p.first + i] = p.r[i];
}

void op_apply_bind_bufs(NvnState& s, const nvn_p_bind_bufs& p) {
    // (deferred binds: the ranges as the game's array held them at the submit, which the host copied into the recording then
    // (nvn_native.c resolve_deferred). Read again at the replay, the array was often the next frame's already (MKW refills it
    // as soon as the submit returns): the terrain patches took other patches' placements (holes in the far terrain, the
    // minimap's triangles).)
    bind_ranges(s, p.ssbo != 0, p.stage, p.first, std::min(p.n, 16), p.r, nullptr);
}

void op_apply_bind_buf(NvnState& s, bool ssbo, const nvn_p_bind_buf& p) {
    const NVNbufferRange r{p.addr, p.size};
    bind_ranges(s, ssbo, p.stage, p.index, 1, &r, nullptr);
}

void apply_bind_buffers(NvnState& s, uint32_t kind, int32_t stage, int32_t first, int32_t n, const MkwVkEngRange* r,
                        uint64_t* ubo_gen) {
    if (kind != MKWVK_ENG_UNIFORM && kind != MKWVK_ENG_STORAGE) return;
    bind_ranges(s, kind == MKWVK_ENG_STORAGE, stage, first, n, r, ubo_gen);
}

void op_apply_bind_handles(NvnState& s, uint32_t op, const nvn_p_bind_handles& p) {
    // (deferred: the handles as of the submit, as the ranges above)
    apply_bind_handles(s, op == NOP_BIND_TEX ? MKWVK_ENG_TEXTURE : op == NOP_BIND_SAMP ? MKWVK_ENG_SAMPLER : MKWVK_ENG_IMAGE,
                       p.stage, p.first, p.n, p.h);
}

void apply_bind_handles(NvnState& s, uint32_t kind, int32_t stage, int32_t first, int32_t n, const uint64_t* h) {
    if (stage < 0 || stage >= kNvnStages || first < 0 || n <= 0) return;
    if (kind != MKWVK_ENG_TEXTURE && kind != MKWVK_ENG_IMAGE && kind != MKWVK_ENG_SAMPLER) return;
    uint64_t* to = kind == MKWVK_ENG_TEXTURE ? s.tex[stage] : kind == MKWVK_ENG_SAMPLER ? s.samp[stage] : s.img[stage];
    const int32_t lim = kind == MKWVK_ENG_IMAGE ? 32 : 128;
    if (first >= lim) return;
    const int32_t m = std::min(n, lim - first);
    if (!handles_unchanged(to + first, h, m)) {   // (the same handles: the draw keeps its descriptors)
        s.bind_gen++;
        s.tex_gen[stage] = s.bind_gen;
    }
    for (int32_t k = 0; k < m; k++) to[first + k] = h[k];
}

void op_apply_stencil(NvnState& s, const nvn_p_stencil& p) {
    for (int f = 0; f < 2; f++) {
        if (!(p.face & (1 << f))) continue;
        if (p.which == 0) s.stencil_value_mask[f] = (uint32_t)p.value_mask;
        else if (p.which == 1) s.stencil_mask[f] = (uint32_t)p.mask;
        else s.stencil_ref[f] = (uint32_t)p.ref;
    }
}

void op_apply_poly_offset(NvnState& s, const nvn_p_poly_offset& p) {
    s.poly_offset[0] = p.factor, s.poly_offset[1] = p.units, s.poly_offset[2] = p.clamp;
}

void op_apply_blend_color(NvnState& s, const nvn_p_blend_color& p) { std::memcpy(s.blend_color, p.rgba, 16); }

void op_apply_restart(NvnState& s, const nvn_p_restart& p) { s.restart = p.enable != 0, s.restart_index = (uint32_t)p.index; }

void op_apply_depth_clamp(NvnState& s, const nvn_p_flag& p) { s.depth_clamp = p.value != 0; }

void op_apply_raster_discard(NvnState& s, const nvn_p_flag& p) { s.raster_discard = p.value != 0; }

void op_apply_render_enable(NvnState& s, const nvn_p_flag& p) { s.render_enabled = p.value != 0; }

void op_apply_set_pool(NvnState& s) {
    s.bind_gen++;
    for (int k = 0; k < kNvnStages; k++) s.tex_gen[k] = s.bind_gen;
}

void op_apply_copy_stride(NvnState& s, const nvn_p_copy_stride& p) { s.copy_stride = p.stride; }

void op_apply_push_const(NvnState& s, const nvn_p_push_const& p, const uint8_t* data, uint32_t avail) {
    if (!p.size || p.size > avail || (uint64_t)p.offset + p.size > sizeof s.cs_push) return;
    const bool same = (uint64_t)p.offset + p.size <= s.cs_push_n && std::memcmp(s.cs_push + p.offset, data, p.size) == 0;
    std::memcpy(s.cs_push + p.offset, data, p.size);
    s.cs_push_n = std::max<uint32_t>(s.cs_push_n, p.offset + p.size);
    if (!same) s.bind_gen++;
}

bool op_apply(NvnState& s, uint32_t op, const uint8_t* a, uint32_t avail) {
    switch (op) {
    case NOP_SET_RT: op_apply_set_rt(s, payload<nvn_p_set_rt>(a, avail)); return true;
    case NOP_VIEWPORTS: op_apply_viewports(s, payload<nvn_p_viewports>(a, avail)); return true;
    case NOP_SCISSOR: op_apply_scissor(s, payload<nvn_p_scissor>(a, avail)); return true;
    case NOP_DEPTH_RANGE: op_apply_depth_range(s, payload<nvn_p_depth_range>(a, avail)); return true;
    case NOP_BIND_PROGRAM: op_apply_bind_program(s, payload<nvn_p_bind_program>(a, avail)); return true;
    case NOP_BIND_STATE: op_apply_bind_state(s, payload<nvn_p_bind_state>(a, avail)); return true;
    case NOP_BIND_VATTR: op_apply_vattr(s, payload<nvn_p_bind_vattr>(a, avail)); return true;
    case NOP_BIND_VSTREAM: op_apply_vstream(s, payload<nvn_p_bind_vstream>(a, avail)); return true;
    case NOP_BIND_VBUF: op_apply_vbuf(s, payload<nvn_p_bind_vbuf>(a, avail)); return true;
    case NOP_BIND_BUFS: op_apply_bind_bufs(s, payload<nvn_p_bind_bufs>(a, avail)); return true;
    case NOP_BIND_UBO: case NOP_BIND_SSBO: op_apply_bind_buf(s, op == NOP_BIND_SSBO, payload<nvn_p_bind_buf>(a, avail)); return true;
    case NOP_BIND_TEX: case NOP_BIND_SAMP: case NOP_BIND_IMG:
        op_apply_bind_handles(s, op, payload<nvn_p_bind_handles>(a, avail));
        return true;
    case NOP_STENCIL: op_apply_stencil(s, payload<nvn_p_stencil>(a, avail)); return true;
    case NOP_POLY_OFFSET: op_apply_poly_offset(s, payload<nvn_p_poly_offset>(a, avail)); return true;
    case NOP_BLEND_COLOR: op_apply_blend_color(s, payload<nvn_p_blend_color>(a, avail)); return true;
    case NOP_PRIMITIVE_RESTART: op_apply_restart(s, payload<nvn_p_restart>(a, avail)); return true;
    case NOP_DEPTH_CLAMP: op_apply_depth_clamp(s, payload<nvn_p_flag>(a, avail)); return true;
    case NOP_RASTER_DISCARD: op_apply_raster_discard(s, payload<nvn_p_flag>(a, avail)); return true;
    case NOP_RENDER_ENABLE: op_apply_render_enable(s, payload<nvn_p_flag>(a, avail)); return true;
    case NOP_SET_TEX_POOL: case NOP_SET_SAMP_POOL: op_apply_set_pool(s); return true;
    case NOP_COPY_STRIDE: op_apply_copy_stride(s, payload<nvn_p_copy_stride>(a, avail)); return true;
    case NOP_PUSH_CONST: {
        const auto p = payload<nvn_p_push_const>(a, avail);
        op_apply_push_const(s, p, a + sizeof p, avail >= sizeof p ? avail - (uint32_t)sizeof p : 0);
        return true;
    }
    default: return false;
    }
}

uint32_t barrier_flags_map(uint32_t flags) {
    // Every NVN barrier bit (including 0) maps to a full barrier in the replay (NOP_BARRIER).
    return flags ? flags : 1u;
}

} // namespace mkwvk
