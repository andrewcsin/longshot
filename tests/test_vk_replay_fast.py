# SPDX-License-Identifier: GPL-3.0-or-later
"""RX_VK_REPLAY_FAST (gpu/vk/replay_fast.h, gpu/vk/mesh_conv.h): replay dispatch fast paths,
mesh_conv::scan tightening, zero-free epoch resets for bank_cache/c1_at, parity checks, and MUST_FAIL variants.

python -I -B tests/test_vk_replay_fast.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
MUST_FAIL = (
    "buf_skip_size",
    "handles_skip_n1",
    "vstream_skip_copy",
    "vbuf_skip_copy",
    "bind_bufs_skip_update",
    "bind_handles_skip_copy",
    "epoch_no_bump",
    "epoch_wrap_broken",
    "scan_skip_indirect_check",
    "scan_barrier_pass",
)

HARNESS = r"""
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#define _Static_assert static_assert
#include "gpu/render/rx_nvn.h"
#include "gpu/vk/mesh_conv.h"
#include "gpu/vk/replay_fast.h"

static int g_fail = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL(%d): %s\n", __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

namespace {

bool baseline_buf_unchanged(int32_t stage, int32_t index, uint64_t addr, uint64_t size,
                            int32_t nstage, int32_t nindex, uint64_t naddr, uint64_t nsize) {
    return stage == nstage && index == nindex && addr == naddr && size == nsize;
}

bool baseline_handles_unchanged(const uint64_t* have, const uint64_t* next, int n) {
    if (n < 0) return false;
    for (int i = 0; i < n; i++)
        if (have[i] != next[i]) return false;
    return true;
}

struct MiniState {
    uint64_t bind_gen = 1;
    uint64_t ubo_gen[8]{};
    uint64_t ssbo_gen[8]{};
    uint64_t tex_gen[8]{};
    nvn_p_bind_buf ubo[8][16]{};
    nvn_p_bind_buf ssbo[8][16]{};
    uint64_t tex[8][128]{};
    uint64_t samp[8][128]{};
    uint64_t img[8][32]{};
    uint32_t vattr[16]{};
    int nvattr = 0;
    nvn_vs_st vstream[16]{};
    NVNbufferRange vbuf[16]{};
    float viewport[16][4]{};
};

void test_mesh_conv_scan() {
    static constexpr uint32_t pass_ops[] = {
        NOP_BEGIN, NOP_JUMP, NOP_CALL, NOP_UPDATE_UB, NOP_SET_RT, NOP_CLEAR_COLOR,
        NOP_CLEAR_DS, NOP_VIEWPORTS, NOP_SCISSOR, NOP_DEPTH_RANGE, NOP_BIND_PROGRAM,
        NOP_BIND_STATE, NOP_BIND_VATTR, NOP_BIND_VSTREAM, NOP_BIND_VBUF, NOP_BIND_UBO,
        NOP_BIND_SSBO, NOP_BIND_TEX, NOP_BIND_SAMP, NOP_STENCIL, NOP_POLY_OFFSET, NOP_DRAW,
        NOP_DRAW_IDX, NOP_SET_TEX_POOL, NOP_SET_SAMP_POOL, NOP_COPY_STRIDE, NOP_BLEND_COLOR,
        NOP_BIND_IMG, NOP_RESET_COUNTER, NOP_DEPTH_CLAMP, NOP_RENDER_ENABLE,
        NOP_RASTER_DISCARD, NOP_RENDER_COND, NOP_PRIMITIVE_RESTART, NOP_BIND_BUFS,
        NOP_DRAW_INDIRECT, NOP_PUSH_CONST
    };
    static constexpr mesh_conv::Ops ops =
        mesh_conv::make_ops(NOP_END, NOP_BARRIER, NOP_DRAW_MESH, pass_ops, sizeof pass_ops / sizeof pass_ops[0]);

    auto push_op = [](std::vector<uint8_t>& buf, uint32_t op, uint32_t size, const void* pay = nullptr, size_t psz = 0) {
        size_t at = buf.size();
        buf.resize(at + size, 0);
        uint32_t h[2] = {op, size};
        std::memcpy(&buf[at], h, 8);
        if (pay && psz) std::memcpy(&buf[at + 8], pay, psz);
    };

    // Edge cases: empty (p == end), barrier immediately, direct mesh draw skipped, truncated mesh draw,
    // broken size < 8, op >= kOpTable, kStopFull by count and by bytes.
    {
        std::vector<uint8_t> s;
        std::vector<mesh_conv::Item> fast_out, base_out;
        uint32_t f_op = 0, b_op = 0;
        const uint8_t* f_at = nullptr;
        const uint8_t* b_at = nullptr;

        // Empty range
        uint8_t dummy = 0;
        CHECK(mesh_conv::scan(ops, &dummy, &dummy, fast_out, 1ull << 20, 256, &f_op, &f_at) == mesh_conv::kStopEnd);
        CHECK(f_at == &dummy && fast_out.empty());

        // Direct mesh draw followed by indirect mesh draw followed by barrier
        struct { int32_t x, y, z, max, stride, kind; uint64_t indirect, count_addr; } dm_dir{1, 2, 1, 10, 8, 0, 0, 0};
        struct { int32_t x, y, z, max, stride, kind; uint64_t indirect, count_addr; } dm_ind{0, 0, 0, 5, 16, 2, 0x12345678ull, 0};
        push_op(s, NOP_BIND_UBO, 32);
        push_op(s, NOP_DRAW_MESH, 48, &dm_dir, sizeof dm_dir);
        push_op(s, NOP_DRAW_MESH, 48, &dm_ind, sizeof dm_ind);
        push_op(s, NOP_BARRIER, 16);

        const auto fw = mesh_conv::scan(ops, s.data(), nullptr, fast_out, 1ull << 20, 256, &f_op, &f_at);
        const auto bw = mesh_conv::scan_baseline(ops, s.data(), nullptr, base_out, 1ull << 20, 256, &b_op, &b_at);
        CHECK(fw == bw && fw == mesh_conv::kStopBarrier);
        CHECK(f_at == b_at);
        CHECK(fast_out.size() == 1 && base_out.size() == 1);
        CHECK(fast_out[0].indirect == 0x12345678ull && fast_out[0].max == 5 && fast_out[0].stride == 16);
    }

    // Randomized 200-stream differential check
    std::mt19937 rng(42);
    for (int iter = 0; iter < 200; iter++) {
        std::vector<uint8_t> s;
        const int nops = 1 + (int)(rng() % 64);
        for (int i = 0; i < nops; i++) {
            uint32_t r = rng() % 100;
            if (r < 55) {
                uint32_t op = pass_ops[rng() % (sizeof pass_ops / sizeof pass_ops[0])];
                uint32_t sz = 8 + 8 * (rng() % 5);
                push_op(s, op, sz);
            } else if (r < 82) {
                struct { int32_t x, y, z, max, stride, kind; uint64_t indirect, count_addr; } dm{};
                dm.max = (rng() % 8 == 0) ? -1 : (int32_t)(1 + rng() % 5000);
                dm.stride = (rng() % 2) ? 8 : 16;
                dm.indirect = (rng() % 4 == 0) ? 0 : (0x20000000ull + (rng() & 0xFFFFu));
                uint32_t sz = (rng() % 12 == 0) ? 40 : 48; // exercise partial payload < sizeof d too
                push_op(s, NOP_DRAW_MESH, sz, &dm, std::min<size_t>(sizeof dm, sz - 8));
            } else if (r < 88) {
                push_op(s, NOP_DISPATCH, 24);
            } else if (r < 93) {
                push_op(s, NOP_BARRIER, 16);
            } else if (r < 96) {
                push_op(s, 300 + (rng() % 50), 16); // >= kOpTable -> Stop
            } else if (r < 98) {
                push_op(s, NOP_BIND_UBO, 4); // broken record size < 8 -> kStopEnd
                break;
            } else {
                push_op(s, NOP_END, 8);
                break;
            }
        }
        push_op(s, NOP_END, 8);

        const uint8_t* end_ptr = (iter % 3 == 0) ? (s.data() + std::min<size_t>(s.size(), 64 + (rng() % 256))) : nullptr;
        // Align end_ptr to a record boundary if non-null
        if (end_ptr) {
            const uint8_t* q = s.data();
            while (q < end_ptr) {
                uint32_t h[2];
                std::memcpy(h, q, 8);
                if (h[1] < 8) break;
                q += h[1];
            }
            end_ptr = q;
        }
        const uint64_t most_bytes = (iter % 5 == 0) ? 480 : (1ull << 20);
        const size_t most_n = (iter % 7 == 0) ? 2 : 256;

        std::vector<mesh_conv::Item> fast_out, base_out;
        uint32_t f_op = 0xDEAD, b_op = 0xDEAD;
        const uint8_t* f_at = nullptr;
        const uint8_t* b_at = nullptr;
        const auto fw = mesh_conv::scan(ops, s.data(), end_ptr, fast_out, most_bytes, most_n, &f_op, &f_at);
        const auto bw = mesh_conv::scan_baseline(ops, s.data(), end_ptr, base_out, most_bytes, most_n, &b_op, &b_at);
        CHECK(fw == bw);
        CHECK(f_at == b_at);
        if (bw == mesh_conv::kStopOp) CHECK(f_op == b_op);
        CHECK(fast_out.size() == base_out.size());
        for (size_t k = 0; k < std::min(fast_out.size(), base_out.size()); k++) {
            CHECK(fast_out[k].op == base_out[k].op);
            CHECK(fast_out[k].indirect == base_out[k].indirect);
            CHECK(fast_out[k].max == base_out[k].max);
            CHECK(fast_out[k].stride == base_out[k].stride);
        }
    }
}

void test_unchanged_and_single_bind_fast_paths() {
    using namespace mkwvk::replay_fast;
    // Exhaustive single-bit differences for buf_unchanged
    const int32_t stages[] = {-1, 0, 1, 5, 7, 8};
    const int32_t indices[] = {-1, 0, 1, 15, 16};
    const uint64_t addrs[] = {0, 1, 0x100000000ull, 0x100000001ull, UINT64_MAX};
    const uint64_t sizes[] = {0, 16, 256, 0x100000000ull, UINT64_MAX};
    for (int32_t st : stages)
        for (int32_t idx : indices)
            for (uint64_t a : addrs)
                for (uint64_t sz : sizes) {
                    CHECK(buf_unchanged(st, idx, a, sz, st, idx, a, sz) ==
                          baseline_buf_unchanged(st, idx, a, sz, st, idx, a, sz));
                    CHECK(buf_unchanged(st, idx, a, sz, st ^ 1, idx, a, sz) ==
                          baseline_buf_unchanged(st, idx, a, sz, st ^ 1, idx, a, sz));
                    CHECK(buf_unchanged(st, idx, a, sz, st, idx ^ 1, a, sz) ==
                          baseline_buf_unchanged(st, idx, a, sz, st, idx ^ 1, a, sz));
                    CHECK(buf_unchanged(st, idx, a, sz, st, idx, a ^ 1, sz) ==
                          baseline_buf_unchanged(st, idx, a, sz, st, idx, a ^ 1, sz));
                    CHECK(buf_unchanged(st, idx, a, sz, st, idx, a, sz ^ 1) ==
                          baseline_buf_unchanged(st, idx, a, sz, st, idx, a, sz ^ 1));
                }

    // handles_unchanged and handles_unchanged_bytes (including unaligned byte offsets and n == 1)
    uint64_t have[32]{};
    uint8_t raw[32 * 8 + 7]{};
    for (int i = 0; i < 32; i++) have[i] = 0x1000ull + (uint64_t)i * 7ull;
    CHECK(handles_unchanged(have, have, -1) == baseline_handles_unchanged(have, have, -1));
    CHECK(handles_unchanged_bytes(have, raw, -1) == false);
    for (int n : {0, 1, 2, 3, 8, 16, 32}) {
        uint8_t* ptr = raw + (n == 1 ? 3 : 1); // intentionally unaligned bytes
        std::memcpy(ptr, have, (size_t)n * 8);
        CHECK(handles_unchanged(have, have, n) == true);
        CHECK(handles_unchanged_bytes(have, ptr, n) == true);
        if (n > 0) {
            for (int flip : {0, n / 2, n - 1}) {
                uint64_t v = have[flip] ^ 0x8000000000000001ull;
                std::memcpy(ptr + (size_t)flip * 8, &v, 8);
                CHECK(handles_unchanged_bytes(have, ptr, n) == false);
                v = have[flip];
                std::memcpy(ptr + (size_t)flip * 8, &v, 8);
            }
        }
    }

    // Exercise production fast paths from gpu/vk/replay_fast.h (NOP_BIND_BUFS, NOP_BIND_TEX/SAMP/IMG,
    // NOP_VIEWPORTS, NOP_BIND_VATTR, NOP_BIND_VSTREAM, NOP_BIND_VBUF) on exact RECN-sized records against baseline.
    static_assert(offsetof(nvn_p_bind_bufs, r) == 24);
    static_assert(sizeof(NVNbufferRange) == 16);
    static_assert(offsetof(NVNbufferRange, address) == 0 && offsetof(NVNbufferRange, size) == 8);
    static_assert(offsetof(nvn_p_bind_handles, h) == 24);

    MiniState base_st{}, fast_st{};
    std::mt19937 rng(12345);
    for (int step = 0; step < 500; step++) {
        const int ssbo = (int)(rng() & 1u);
        const int stage = (int)(rng() % 9) - 1; // include -1 and 8 (out of bounds)
        const int first = (int)(rng() % 18) - 1;
        const int n = (step % 3 == 0) ? 1 : (int)(rng() % 5); // heavy bias on b.n == 1 + 0..4
        std::vector<uint8_t> rec(24 + (size_t)n * 16, 0);
        BindBufsHdr hdr{ssbo, stage, first, n, 0};
        std::memcpy(rec.data(), &hdr, 24);
        for (int i = 0; i < n; i++) {
            NVNbufferRange r{(rng() % 3 == 0) ? 0x9000ull : (0x80000000ull + (rng() & 7u) * 64ull), 256u + (rng() & 1u) * 64u};
            std::memcpy(rec.data() + 24 + (size_t)i * 16, &r, 16);
        }

        // Baseline NOP_BIND_BUFS
        {
            nvn_p_bind_bufs b{};
            std::memcpy(&b, rec.data(), std::min(sizeof b, rec.size()));
            for (int i = 0; i < b.n && i < 16; i++) {
                const int index = b.first + i;
                if (b.stage < 0 || b.stage >= 8 || index < 0 || index >= 16) continue;
                nvn_p_bind_buf& u = (b.ssbo ? base_st.ssbo : base_st.ubo)[b.stage][index];
                if (!baseline_buf_unchanged(u.stage, u.index, u.addr, u.size, b.stage, index, b.r[i].address, b.r[i].size)) {
                    base_st.bind_gen++;
                    if (b.ssbo) base_st.ssbo_gen[b.stage] = base_st.bind_gen;
                    else base_st.ubo_gen[b.stage] = base_st.bind_gen;
                }
                u.stage = b.stage, u.index = index, u.addr = b.r[i].address, u.size = b.r[i].size;
            }
        }
        // Production fast path (replay_fast::apply_bind_bufs_fast)
        CHECK(apply_bind_bufs_fast(fast_st.ubo, fast_st.ssbo, fast_st.ubo_gen, fast_st.ssbo_gen,
                                   fast_st.bind_gen, 8, rec.data(), rec.size()));
        CHECK(std::memcmp(&base_st, &fast_st, sizeof base_st) == 0);

        // Handles bind (n == 1 fast path & n > 1)
        const int kind = step % 3; // 0: tex, 1: samp, 2: img
        const int lim = kind == 2 ? 32 : 128;
        const int hfirst = (int)(rng() % (lim + 2)) - 1;
        const int hn = (step % 2 == 0) ? 1 : (int)(rng() % 6);
        std::vector<uint8_t> hrec(24 + (size_t)hn * 8, 0);
        BindHandlesHdr hhdr{stage, hfirst, hn, 0, 0};
        std::memcpy(hrec.data(), &hhdr, 24);
        for (int i = 0; i < hn; i++) {
            uint64_t h = (rng() % 2 == 0) ? 0x5555ull : (0x10000ull + (rng() & 7u));
            std::memcpy(hrec.data() + 24 + (size_t)i * 8, &h, 8);
        }
        // Baseline handles
        {
            nvn_p_bind_handles b{};
            std::memcpy(&b, hrec.data(), std::min(sizeof b, hrec.size()));
            if (b.stage >= 0 && b.stage < 8 && b.first >= 0) {
                uint64_t* to = kind == 0 ? base_st.tex[b.stage] : kind == 1 ? base_st.samp[b.stage] : base_st.img[b.stage];
                int bn = 0;
                while (bn < b.n && b.first + bn < lim) bn++;
                if (!baseline_handles_unchanged(to + b.first, b.h, bn)) {
                    base_st.bind_gen++;
                    base_st.tex_gen[b.stage] = base_st.bind_gen;
                }
                for (int k = 0; k < bn; k++) to[b.first + k] = b.h[k];
            }
        }
        // Production fast path (replay_fast::apply_bind_handles_fast)
        CHECK(apply_bind_handles_fast(fast_st.tex, fast_st.samp, fast_st.img, fast_st.tex_gen,
                                      fast_st.bind_gen, 8, kind, hrec.data(), hrec.size()));
        CHECK(std::memcmp(&base_st, &fast_st, sizeof base_st) == 0);

        // NOP_VIEWPORTS (n == 1 fast path & n > 1 fallback)
        {
            const int vfirst = (int)(rng() % 18);
            const int vn = (step % 2 == 0) ? 1 : (int)(rng() % 4);
            std::vector<uint8_t> vrec(8 + (size_t)vn * 16, 0);
            int32_t vhdr[2]{vfirst, vn};
            std::memcpy(vrec.data(), vhdr, 8);
            for (int i = 0; i < vn; i++) {
                float vp[4]{(float)(step + i), (float)vfirst, 1280.0f, 720.0f};
                std::memcpy(vrec.data() + 8 + (size_t)i * 16, vp, 16);
            }
            {
                nvn_p_viewports b{};
                std::memcpy(&b, vrec.data(), std::min(sizeof b, vrec.size()));
                for (int i = 0; i < b.n && b.first + i < 16; i++)
                    std::memcpy(base_st.viewport[b.first + i], b.v[i], 16);
            }
            if (!apply_viewports_fast(fast_st.viewport, vrec.data(), vrec.size())) {
                nvn_p_viewports b{};
                std::memcpy(&b, vrec.data(), std::min(sizeof b, vrec.size()));
                for (int i = 0; i < b.n && b.first + i < 16; i++)
                    std::memcpy(fast_st.viewport[b.first + i], b.v[i], 16);
            } else {
                CHECK(vn == 1 && (unsigned)vfirst < 16u);
            }
            CHECK(std::memcmp(&base_st, &fast_st, sizeof base_st) == 0);
        }

        // NOP_BIND_VATTR
        {
            const int an = (step % 3 == 0) ? 1 : (int)(rng() % 17);
            std::vector<uint8_t> arec(8 + (size_t)an * 4, 0);
            int32_t ahdr[2]{0, an};
            std::memcpy(arec.data(), ahdr, 8);
            for (int i = 0; i < an; i++) {
                uint32_t attr = 0x100u + (uint32_t)((rng() & 0xFFu) + (uint32_t)i);
                std::memcpy(arec.data() + 8 + (size_t)i * 4, &attr, 4);
            }
            {
                nvn_p_bind_vattr b{};
                std::memcpy(&b, arec.data(), std::min(sizeof b, arec.size()));
                std::memset(base_st.vattr, 0, sizeof base_st.vattr);
                for (int i = 0; i < b.n && i < 16; i++) base_st.vattr[i] = b.st[i];
                base_st.nvattr = std::min(b.n, 16);
            }
            CHECK(apply_bind_vattr_fast(fast_st.vattr, fast_st.nvattr, arec.data(), arec.size()));
            CHECK(std::memcmp(&base_st, &fast_st, sizeof base_st) == 0);
        }

        // NOP_BIND_VSTREAM (n == 1 fast path & n > 1)
        {
            const int sn = (step % 2 == 0) ? 1 : (int)(rng() % 17);
            std::vector<uint8_t> srec(8 + (size_t)sn * 8, 0);
            int32_t shdr[2]{0, sn};
            std::memcpy(srec.data(), shdr, 8);
            for (int i = 0; i < sn; i++) {
                nvn_vs_st st{16u + (uint32_t)(rng() & 63u), (uint32_t)(rng() & 3u)};
                std::memcpy(srec.data() + 8 + (size_t)i * 8, &st, 8);
            }
            {
                nvn_p_bind_vstream b{};
                std::memcpy(&b, srec.data(), std::min(sizeof b, srec.size()));
                for (int i = 0; i < b.n && i < 16; i++) base_st.vstream[i] = b.st[i];
            }
            CHECK(apply_bind_vstream_fast(fast_st.vstream, srec.data(), srec.size()));
            CHECK(std::memcmp(&base_st, &fast_st, sizeof base_st) == 0);
        }

        // NOP_BIND_VBUF (n == 1 fast path & n > 1)
        {
            const int bfirst = (int)(rng() % 18);
            const int bn = (step % 2 == 0) ? 1 : (int)(rng() % 6);
            std::vector<uint8_t> brec(8 + (size_t)bn * 16, 0);
            int32_t bhdr[2]{bfirst, bn};
            std::memcpy(brec.data(), bhdr, 8);
            for (int i = 0; i < bn; i++) {
                NVNbufferRange r{0x70000000ull + (uint64_t)(rng() & 0xFFu) * 16ull, 64u + (uint64_t)(rng() & 0x3FFu)};
                std::memcpy(brec.data() + 8 + (size_t)i * 16, &r, 16);
            }
            {
                nvn_p_bind_vbuf b{};
                std::memcpy(&b, brec.data(), std::min(sizeof b, brec.size()));
                for (int i = 0; i < b.n && b.first + i < 16; i++) base_st.vbuf[b.first + i] = b.r[i];
            }
            CHECK(apply_bind_vbuf_fast(fast_st.vbuf, brec.data(), brec.size()));
            CHECK(std::memcmp(&base_st, &fast_st, sizeof base_st) == 0);
        }
    }
}

void test_epoch_map_and_bank_cache_reuse() {
    using namespace mkwvk::replay_fast;
    // 1. EpochMap (c1_at) reuse across multiple recordings + stale epoch invalidation + wraparound
    EpochMap<uintptr_t, std::pair<uint64_t, uint64_t>> c1;
    for (int i = 0; i < 64; i++) {
        c1[0x100000ull + (uintptr_t)i * 64u] = {1ull, (uint64_t)i * 16u};
    }
    CHECK(c1.size() == 64);
    const size_t warmed_cap = c1.capacity();
    CHECK(warmed_cap >= 128);

    for (int rec = 0; rec < 200; rec++) {
        c1.reset_epoch();
        CHECK(c1.size() == 0);
        CHECK(c1.capacity() == warmed_cap); // capacity preserved, zero heap frees/reallocs
        // Insert a fresh key so count_ > 0 and find() actively probes slots_; stale keys from earlier recordings MUST still miss!
        c1[0x99999900ull + (uintptr_t)rec] = {1ull, 1ull};
        for (int i = 0; i < 64; i++) {
            CHECK(c1.find(0x100000ull + (uintptr_t)i * 64u) == c1.end());
        }
        if (g_fail) return;
        c1.reset_epoch();
        // Re-populate up to 64 keys with recording-specific offsets
        for (int i = 0; i < 64; i++) {
            const uintptr_t k = 0x100000ull + (uintptr_t)i * 64u;
            c1[k] = {(uint64_t)(rec + 2), (uint64_t)(rec * 1000 + i)};
            auto* it = c1.find(k);
            CHECK(it != c1.end() && it->second.first == (uint64_t)(rec + 2) && it->second.second == (uint64_t)(rec * 1000 + i));
        }
        CHECK(c1.size() == 64);
        CHECK(c1.capacity() == warmed_cap);
    }

    // Wraparound test (epoch 1 -> ... -> UINT64_MAX -> 1)
    c1.reset_epoch();
    c1.set_epoch_for_test(1);
    c1[0xDEAD0000ull] = {88ull, 666ull}; // written at epoch 1
    CHECK(c1.find(0xDEAD0000ull) != c1.end());
    c1.set_epoch_for_test(UINT64_MAX);
    c1.reset_epoch(); // wraps from UINT64_MAX -> 0 -> 1 and clears stale epoch-1 slots!
    CHECK(c1.epoch() == 1);
    CHECK(c1.size() == 0);
    c1[0xBEEF0000ull] = {1ull, 1ull}; // count_ > 0 at epoch 1: find() actively probes slots_
    CHECK(c1.find(0xDEAD0000ull) == c1.end());

    // 2. BankCache epoch invalidation and buffer capacity reuse across recordings
    struct MockBankCache {
        uint64_t at = UINT64_MAX;
        uint64_t buf = 0;
        uint64_t bind_gen = ~0ull;
        uint64_t epoch = 0;
        uint32_t size = 0;
        std::vector<uint8_t> bytes;
    };
    std::array<std::array<MockBankCache, 8>, 2> bc{};
    uint64_t bc_epoch = 1;
    // Warm up slot [0][2] with 256-byte bank upload in recording 0
    {
        MockBankCache& c = bc[0][2];
        c.at = 0x400;
        c.buf = 1;
        c.bind_gen = 42;
        c.epoch = bc_epoch;
        c.size = 256;
        c.bytes.resize(256, 0xAB);
    }
    const uint8_t* const warmed_ptr = bc[0][2].bytes.data();
    const size_t warmed_bytes_cap = bc[0][2].bytes.capacity();
    CHECK(warmed_bytes_cap >= 256);

    for (int rec = 1; rec <= 20; rec++) {
        bc_epoch++;
        MockBankCache& c = bc[0][2];
        // Even with identical bind_gen == 42 and c.at == 0x400, stale epoch MUST NOT hit!
        const bool valid = (c.epoch == bc_epoch) && c.at != UINT64_MAX;
        CHECK(!valid);
        // Re-populate in place without freeing or reallocating c.bytes
        c.at = 0x800 + (uint64_t)rec * 16;
        c.buf = (uint64_t)(rec + 1);
        c.bind_gen = 42;
        c.epoch = bc_epoch;
        c.size = 256;
        c.bytes.resize(256);
        std::memset(c.bytes.data(), rec & 0xFF, 256);
        CHECK(c.bytes.data() == warmed_ptr);
        CHECK(c.bytes.capacity() == warmed_bytes_cap);
        // Within the same recording, hit succeeds!
        CHECK((c.epoch == bc_epoch) && c.at != UINT64_MAX && c.bind_gen == 42 && c.size >= 256);
    }
}

void test_env_and_telemetry() {
    using namespace mkwvk::replay_fast;
    CHECK(parse_env(nullptr) == 1);
    CHECK(parse_env("") == 1);
    CHECK(parse_env("1") == 1);
    CHECK(parse_env("0") == 0);
    CHECK(parse_env("off") == 0);
    CHECK(parse_env("false") == 0);
    CHECK(parse_env("no") == 0);
    CHECK(parse_env("check") == 2);

    t_recordings = 0;
    g_checks.store(0);
    g_mismatches.store(0);
    g_check_ever.store(false);
    int periodic_logs = 0, close_logs = 0;
    for (int r = 0; r < 120; r++) {
        begin_recording(2, [&](uint64_t c, uint64_t m) {
            (void)c; (void)m;
            periodic_logs++;
        });
        record_check(true);
    }
    CHECK(periodic_logs == 2); // logged at recording 60 and 120
    CHECK(g_checks.load() == 120 && g_mismatches.load() == 0);
    teardown_log([&](uint64_t c, uint64_t m) {
        CHECK(c == 120 && m == 0);
        close_logs++;
    });
    CHECK(close_logs == 1);
}

} // namespace

int main() {
    test_mesh_conv_scan();
    test_unchanged_and_single_bind_fast_paths();
    test_epoch_map_and_bank_cache_reuse();
    test_env_and_telemetry();
    if (g_fail) {
        std::fprintf(stderr, "FAILED %d checks\n", g_fail);
        return 1;
    }
    std::printf("PASS: vk_replay_fast unit tests (mesh_conv::scan, buf/handles_unchanged, b.n==1 fast paths, epoch reuse, telemetry)\n");
    return 0;
}
"""


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def source_checks(src):
    sw = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_REPLAY_FAST," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_REPLAY_FAST, ...)")
    ab = (src / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_REPLAY_FAST": "gpu/vk/vk_replay.cpp"' not in ab:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_REPLAY_FAST": "gpu/vk/vk_replay.cpp"')

    replay = (src / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    if '#include "replay_fast.h"' not in replay:
        fail('gpu/vk/vk_replay.cpp does not #include "replay_fast.h"')
    beg = block(replay, "Recording& begin_recording(uint64_t value) {")
    if 'ab_value("RX_VK_REPLAY_FAST"' not in beg or "replay_fast::begin_recording(" not in beg:
        fail("vk_replay.cpp begin_recording does not latch RX_VK_REPLAY_FAST via ab_value")
    if "void replay_fast_close()" not in replay or "[replay_fast] checks=%llu mismatches=%llu" not in replay:
        fail("vk_replay.cpp is missing replay_fast_close() or [replay_fast] telemetry log format")
    mc = block(replay, "void mesh_conv_at_barrier(VkCommandBuffer cmd, const uint8_t* next, const uint8_t* end")
    if "mesh_conv::scan(" not in mc or "mesh_batch_maybe_live" not in mc:
        fail("vk_replay.cpp mesh_conv_at_barrier does not wire scan and empty-batch skip")
    rp = block(replay, "void replay(VkCommandBuffer& cmd, NvnState& s, const uint8_t* p, const TurfActorSnapshot& turf_actor")
    for fn in (
        "replay_fast::prefetch_op(",
        "replay_fast::buf_unchanged(",
        "replay_fast::apply_viewports_fast(",
        "replay_fast::apply_bind_vattr_fast(",
        "replay_fast::apply_bind_vstream_fast(",
        "replay_fast::apply_bind_vbuf_fast(",
        "replay_fast::apply_bind_bufs_fast(",
        "replay_fast::apply_bind_handles_fast(",
    ):
        if fn not in rp:
            fail("vk_replay.cpp replay() does not wire " + fn)

    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "replay_fast.h"' not in draw:
        fail('gpu/vk/vk_draw.cpp does not #include "replay_fast.h"')
    if "replay_fast::EpochMap<uintptr_t, std::pair<VkBuffer, uint64_t>> c1_at;" not in draw:
        fail("vk_draw.cpp RecordingRes::c1_at does not use replay_fast::EpochMap")
    db = block(draw, "void draw_begin_recording(int slot, VkCommandBuffer cmd, uint64_t value) {")
    if "r.c1_at.reset_epoch()" not in db or "bank_cache_epoch" not in db or "pass().reset()" not in db:
        fail("vk_draw.cpp draw_begin_recording does not use epoch invalidation and capacity-preserving resets")

    main_cpp = (src / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    if "replay_fast_close();" not in block(main_cpp, "void mkwvk_close_asked(void) {"):
        fail("gpu/vk/vk_main.cpp mkwvk_close_asked does not call replay_fast_close()")

    for untouched in ("gpu/vk/vk_internal.h", "gpu/vk/vk_shader.h", "gpu/vk/vk_shader.cpp",
                      "gpu/vk/vk_state.h", "gpu/vk/vk_api.h"):
        if "replay_fast" in (src / untouched).read_text(encoding="utf-8"):
            fail("%s must not reference replay_fast" % untouched)


def mutate_sources(rf_text, mc_text, variant):
    if variant is None:
        return rf_text, mc_text
    if variant == "buf_skip_size":
        old = "((addr ^ naddr) | (size ^ nsize) | si_diff) == 0"
        assert old in rf_text
        return rf_text.replace(old, "((addr ^ naddr) | ((void)size, (void)nsize, 0ull) | si_diff) == 0", 1), mc_text
    if variant == "handles_skip_n1":
        old = "    if (n == 1) {\n        uint64_t v;\n        std::memcpy(&v, next_bytes, sizeof v);\n        return have[0] == v;\n    }"
        assert old in rf_text
        return rf_text.replace(old, "    if (n == 1) { (void)have; (void)next_bytes; return true; }", 1), mc_text
    if variant == "vstream_skip_copy":
        old = "    if (vn[1] == 1) std::memcpy(&vstream[0], a + 8, 8);"
        assert old in rf_text
        return rf_text.replace(old, "    if (vn[1] == 1) { (void)vstream; (void)a; }", 1), mc_text
    if variant == "vbuf_skip_copy":
        old = "        std::memcpy(&vbuf[vn[0]], a + 8, 16);"
        assert old in rf_text
        return rf_text.replace(old, "        { (void)vbuf; (void)a; }", 1), mc_text
    if variant == "bind_bufs_skip_update":
        old = "                u.stage = bh.stage, u.index = bh.first, u.addr = addr, u.size = size;"
        assert old in rf_text
        return rf_text.replace(old, "                (void)u;", 1), mc_text
    if variant == "bind_handles_skip_copy":
        old = "            to[bh.first] = v;"
        assert old in rf_text
        return rf_text.replace(old, "            (void)v;", 1), mc_text
    if variant == "epoch_no_bump":
        old = "        if (++epoch_ == 0) {"
        assert old in rf_text
        return rf_text.replace(old, "        if (false && ++epoch_ == 0) {", 1), mc_text
    if variant == "epoch_wrap_broken":
        old = "            for (Slot& s : slots_) s.epoch = 0;"
        assert old in rf_text
        return rf_text.replace(old, "            (void)0;", 1), mc_text
    if variant == "scan_skip_indirect_check":
        old = "            if (indirect) {\n                const uint32_t n ="
        assert old in mc_text
        return rf_text, mc_text.replace(old, "            {\n                const uint32_t n =", 1)
    if variant == "scan_barrier_pass":
        old = "    if (barrier < kOpTable) o.scan_act[barrier] = kActBarrier;"
        assert old in mc_text
        return rf_text, mc_text.replace(old, "    (void)barrier;", 1)
    raise ValueError("unknown variant: " + variant)


def build_and_run(cxx, src, tmp, variant=None):
    vdir = tmp / (variant or "good")
    vdir.mkdir(parents=True, exist_ok=True)
    # Copy gpu/render/rx_nvn.h + stub nvn_api.h, and mutated gpu/vk/{replay_fast.h, mesh_conv.h}
    (vdir / "gpu/render").mkdir(parents=True, exist_ok=True)
    (vdir / "gpu/vk").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src / "gpu/render/rx_nvn.h", vdir / "gpu/render/rx_nvn.h")
    shutil.copyfile(src / "gpu/render/nvn_api.h", vdir / "gpu/render/nvn_api.h")
    rf_text, mc_text = mutate_sources(
        (src / "gpu/vk/replay_fast.h").read_text(encoding="utf-8"),
        (src / "gpu/vk/mesh_conv.h").read_text(encoding="utf-8"),
        variant,
    )
    (vdir / "gpu/vk/replay_fast.h").write_text(rf_text, encoding="utf-8")
    (vdir / "gpu/vk/mesh_conv.h").write_text(mc_text, encoding="utf-8")

    cpp = vdir / "test.cpp"
    cpp.write_text(HARNESS, encoding="utf-8")
    exe = vdir / ("vk_replay_fast_test.exe" if os.name == "nt" else "vk_replay_fast_test")
    cmd = [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
           "-I" + str(vdir), "-I" + str(vdir / "gpu/render"), str(cpp), "-o", str(exe)]
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180, creationflags=flags)
    if r.returncode:
        print(r.stdout + r.stderr)
        fail("compile failed for " + (variant or "good"))
    run_env = os.environ.copy()
    cxx_dir = str(Path(cxx).resolve().parent)
    run_env["PATH"] = cxx_dir + os.pathsep + run_env.get("PATH", "")
    r = subprocess.run([str(exe)], env=run_env, capture_output=True, text=True, timeout=60, creationflags=flags)
    return r.returncode, (r.stdout + r.stderr).strip()


def pick_cxx(requested):
    if requested:
        p = shutil.which(requested)
        if p:
            return p
        if Path(requested).is_file():
            return requested
        raise SystemExit("C++ compiler not found: " + requested)
    for cand in (os.environ.get("CXX", ""), "clang++", "g++", "c++"):
        if not cand:
            continue
        p = shutil.which(cand)
        if p:
            return p
        if Path(cand).is_file():
            return cand
    raise SystemExit("C++ compiler not found (tried CXX, clang++, g++, c++)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    cxx = pick_cxx(args.cxx)
    src = args.source
    if not (src / "gpu/vk/replay_fast.h").exists():
        fail("gpu/vk/replay_fast.h is missing")
    source_checks(src)
    with tempfile.TemporaryDirectory(prefix="longshot-vk-replay-fast-") as folder:
        tmp = Path(folder)
        rc, out = build_and_run(cxx, src, tmp, None)
        print(out)
        if rc != 0:
            fail("vk_replay_fast verification failed")
        for v in MUST_FAIL:
            rc, out = build_and_run(cxx, src, tmp, v)
            if rc == 0:
                fail("broken variant %s was not caught" % v)
            print("caught broken variant %s: %s" % (v, out.splitlines()[0] if out else "nonzero exit"))
    print("PASS: gpu/vk/replay_fast.h & mesh_conv.h verified (%d broken variants caught)" % len(MUST_FAIL))


if __name__ == "__main__":
    main()
