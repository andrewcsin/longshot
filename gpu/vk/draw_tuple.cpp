// The abstract GPU effect's encoding (draw_tuple.h; tests/data/effect_golden.txt, tests/test_engine_abi.py)
#include "draw_tuple.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <iterator>
#include <initializer_list>
#include <map>
#include <utility>

#include "astc_reuse.h"

namespace mkwvk::tuple {
namespace {

static_assert(sizeof(nvn_chmask_st) == 4 && sizeof(nvn_ms_st) == 10, "draw_tuple.h's sizes: these two are put whole");

void hex(std::string& out, uint64_t v) {
    char b[20];
    out.append(b, (size_t)std::snprintf(b, sizeof b, "%" PRIx64, v));
}

/// A value's bytes as the renderer holds it (little-endian: every target the renderer is built for)
template <class T>
void put(std::string& out, const T& v) {
    out.append(reinterpret_cast<const char*>(&v), sizeof v);
}

uint64_t xxh(const std::string& bytes) {
    return astc_reuse::xxh64(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), 0);
}

/// A state word's named fields packed from bit 0 in declaration order (its unused bits 0: the renderer's copies leave
/// whatever was there in them)
uint64_t word(std::initializer_list<std::pair<uint64_t, int>> fields) {
    uint64_t w = 0;
    int at = 0;
    for (const auto& [v, bits] : fields) w |= (v & ((1ull << bits) - 1)) << at, at += bits;
    return w;
}
void put_blend(std::string& b, const nvn_blend_st& v) {
    put(b, word({{v.target, 3}, {v.src_rgb, 7}, {v.dst_rgb, 7}, {v.src_a, 7}, {v.dst_a, 7}, {v.eq_rgb, 3}, {v.eq_a, 3}}));
}
void put_view(std::string& b, const nvn_view& v) {
    put(b, (uint8_t)word({{v.set_levels, 1}, {v.set_layers, 1}, {v.set_format, 1}, {v.set_target, 1}, {v.set_swizzle, 1}}));
    put(b, v.base_level), put(b, v.nlevels), put(b, v.target), put(b, v.min_layer), put(b, v.nlayers), put(b, v.format);
    put(b, v.swz), put(b, (uint16_t)0);
}

/// The B lines of the stages in the mask (bit k: stage k)
void bind_lines(const NvnState& s, uint32_t stages, std::string& out) {
    auto line = [&](char k, int stage, int slot, uint64_t value, uint64_t size) {
        out += "B ";
        out += k;
        out += ' ' + std::to_string(stage) + ' ' + std::to_string(slot) + ' ';
        hex(out, value);
        out += ' ';
        hex(out, size);
        out += '\n';
    };
    auto buffers = [&](char k, const nvn_p_bind_buf (&b)[kNvnStages][16]) {
        for (int st = 0; st < kNvnStages; st++)
            if (stages >> st & 1)
                for (int i = 0; i < 16; i++)
                    if (b[st][i].addr || b[st][i].size) line(k, st, i, b[st][i].addr, b[st][i].size);
    };
    auto handles = [&](char k, const auto& h) {
        for (int st = 0; st < kNvnStages; st++)
            if (stages >> st & 1)
                for (int i = 0; i < (int)(sizeof h[st] / sizeof h[st][0]); i++)
                    if (h[st][i]) line(k, st, i, h[st][i], 0);
    };
    buffers('u', s.ubo);
    buffers('s', s.ssbo);
    handles('t', s.tex);
    handles('i', s.img);
    handles('m', s.samp);
}

std::string fixed_bytes(const NvnState& s) {
    std::string b;
    b.reserve(433);
    for (const nvn_blend_st& v : s.blend) put_blend(b, v);
    put(b, (uint32_t)word({{s.color.blend_en, 8}, {s.color.logic_op, 4}, {s.color.alpha_func, 4}}));
    put(b, s.chmask), put(b, s.ms);
    put(b, (uint32_t)word({{s.poly.cull, 2}, {s.poly.front, 1}, {s.poly.mode, 2}, {s.poly.offset_en, 3}}));
    const nvn_ds_st& d = s.ds;
    put(b, word({{d.dt, 1}, {d.dw, 1}, {d.df, 4}, {d.st, 1}, {d.sf_f, 4}, {d.sf_b, 4}, {d.fail_f, 4}, {d.zfail_f, 4},
                 {d.zpass_f, 4}, {d.fail_b, 4}, {d.zfail_b, 4}, {d.zpass_b, 4}}));
    put(b, s.viewport), put(b, s.depth_near), put(b, s.depth_far), put(b, s.scissor);
    put(b, s.stencil_value_mask), put(b, s.stencil_mask), put(b, s.stencil_ref);
    put(b, s.poly_offset), put(b, s.blend_color);
    put(b, (uint8_t)s.restart), put(b, s.restart_index), put(b, (uint8_t)s.depth_clamp), put(b, (uint8_t)s.raster_discard);
    return b;
}

/// A target's identity: its storage's GPU address, format, width and height (0s for none), never the pointer (the state
/// holds the recorder's host copy of the texture object: host/nvn_native.c tex_copy)
void put_tex(std::string& b, const nvn_tex* t) {
    put(b, t ? t->gpu : 0), put(b, (uint32_t)(t ? t->d.format : 0)), put(b, t ? t->d.width : 0u);
    put(b, t ? t->d.height : 0u);
}

std::string target_bytes(const NvnState& s) {
    std::string b;
    b.reserve(337);
    put(b, s.rt.n);
    for (const nvn_tex* t : s.rt.color) put_tex(b, t);
    for (const nvn_view& v : s.rt.cview) put_view(b, v);
    put(b, s.rt.has_cview);
    put_tex(b, s.rt.depth);
    put_view(b, s.rt.dview);
    put(b, s.rt.has_dview);
    return b;
}

std::string vertex_bytes(const NvnState& s) {
    std::string b;
    const int n = s.nvattr < 0 ? 0 : s.nvattr > 16 ? 16 : s.nvattr;
    b.append(reinterpret_cast<const char*>(s.vattr), (size_t)n * 4);
    for (const nvn_vs_st& v : s.vstream) put(b, v.stride), put(b, v.divisor);
    for (const NVNbufferRange& r : s.vbuf) put(b, (uint64_t)r.address), put(b, r.size);
    return b;
}

void hash_field(std::string& out, const char* name, uint64_t h) {
    char b[40];
    out.append(b, (size_t)std::snprintf(b, sizeof b, " %s=%016" PRIx64, name, h));
}

} // namespace

void state_lines(const NvnState& s, std::string& out) { bind_lines(s, 0xff, out); }

void op_line(const NvnState& s, const Args& a, uint64_t prog, std::string& out) {
    const bool draw = a.op == 1;
    out += "D " + std::to_string(a.op) + " p=";
    hex(out, prog);
    out += " a=";
    const uint64_t fields[] = {a.count, a.instances, a.first, a.base_vertex, a.base_instance, a.primitive, a.index_type,
                               a.index_address, a.indirect};
    const uint64_t groups[] = {a.x, a.y, a.z, a.indirect};
    const uint64_t* f = draw ? fields : groups;
    const size_t n = draw ? std::size(fields) : std::size(groups);
    for (size_t i = 0; i < n; i++) {
        if (i) out += ',';
        hex(out, f[i]);
    }
    std::string binds;
    bind_lines(s, draw ? 0xdf : 0x20, binds);   // (a draw: every stage but compute; a dispatch: compute's)
    hash_field(out, "b", xxh(binds));
    if (draw) {
        out += " pc=0";
        hash_field(out, "ff", xxh(fixed_bytes(s)));
        hash_field(out, "rt", xxh(target_bytes(s)));
        hash_field(out, "vb", xxh(vertex_bytes(s)));
    } else {
        const size_t n_push = std::min<size_t>(s.cs_push_n, sizeof s.cs_push);
        hash_field(out, "pc", xxh(std::string(reinterpret_cast<const char*>(s.cs_push), n_push)));
        out += " ff=0 rt=0 vb=0";
    }
    out += s.render_enabled ? " c=1\n" : " c=0\n";
}

uint64_t op_hash(const NvnState& s, const Args& a, uint64_t prog) {
    std::string line;
    op_line(s, a, prog, line);
    return xxh(line);
}

void q_barrier_line(uint32_t flags, std::string& out) {
    out += "Q barrier ";
    hex(out, flags);
    out += '\n';
}

void q_signal_line(uint64_t addr, uint32_t value, uint32_t mode, std::string& out) {
    out += "Q signal ";
    hex(out, addr);
    out += ' ';
    hex(out, value);
    out += ' ';
    hex(out, mode);
    out += '\n';
}

void q_wait_line(uint64_t addr, uint32_t value, uint32_t mode, std::string& out) {
    out += "Q wait ";
    hex(out, addr);
    out += ' ';
    hex(out, value);
    out += ' ';
    hex(out, mode);
    out += '\n';
}

void q_counter_line(uint32_t type, uint64_t addr, std::string& out) {
    out += "Q counter ";
    hex(out, type);
    out += ' ';
    hex(out, addr);
    out += '\n';
}

void q_copy_line(uint64_t src, uint64_t dst, const void* regions, uint32_t region_bytes, std::string& out) {
    out += "Q copy ";
    hex(out, src);
    out += ' ';
    hex(out, dst);
    const uint64_t h =
        astc_reuse::xxh64(region_bytes ? static_cast<const uint8_t*>(regions) : nullptr, region_bytes, 0);
    char b[24];
    out.append(b, (size_t)std::snprintf(b, sizeof b, " %016" PRIx64 "\n", h));
}

void q_submit_line(uint64_t queue, std::string& out) {
    out += "Q submit ";
    hex(out, queue);
    out += '\n';
}

void q_end_line(std::string& out) { out += "Q end\n"; }

void store_lines(const std::vector<Byte>& initial, const std::vector<Byte>& stores, uint64_t x0, std::string& out) {
    std::map<uint64_t, uint8_t> before, after;
    for (const Byte& b : initial) before[b.addr] = b.value;
    for (const Byte& b : stores) after[b.addr] = b.value;
    for (const auto& [addr, value] : after) {
        const auto was = before.find(addr);
        if (value == (was == before.end() ? 0 : was->second)) continue;
        out += "W ";
        hex(out, addr);
        out += ' ';
        hex(out, value);
        out += '\n';
    }
    out += "X ";
    hex(out, x0);
    out += '\n';
}

} // namespace mkwvk::tuple
