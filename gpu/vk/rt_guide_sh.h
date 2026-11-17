// SPDX-License-Identifier: GPL-3.0-or-later
// The guide stores for the game's spherical-harmonics ground programs (ours, not #727's; rt_guide_spirv.h calls it, docs/ray-tracing.md, Guide buffers, "The programs with no cube").
//
// The terrain's colour programs of the c47fca91e9571382 family (and the nine of the same make that the census line named at the Hyrule Field save: 5fbaa372e5b10593, c27cdc811db1c770, 12daa3fb6e9f429f, c8c2e031485dba68,
// 7c15a8a15c3c25f1, 154f1dcf49e89946, 4f23e6afd94d0324, f1adbd896dfeefad, with c47fca91e9571382, b72ac1b4e29f8483 and ef010f268399d2f3) light by spherical harmonics from the constant banks: no environment cube, no
// lighting loop, so the guide patch's recognition (the stores go after the specular lookup of the cube, the albedo is the invariant factor of a loop's accumulators) found nothing and the pixels they drew kept the game's
// colour among the mode's lit ones, in the shape of their triangles. What they have instead, read in the disassembly of c47fca91e9571382 (work/rt/research, spvexpr.py):
//   the colour       out_c = NMax(0, sun_c * (A_c * s1) * s2) + NMax(0, A_c * (ambient_c)): the albedo A_c is the factor both terms share, for each of the three channels
//   the normal       a 3x3 of the constant bank applied to the interpolated normal: three results Fma(z, c[k+2], Fma(y, c[k], x * c[k+1])) of the same x, y, z for k, k + 4 and k + 8, the shading normal in the
//                    space the harmonics are evaluated in (their L1 band is dotted with exactly these three, in the order x, y, z)
// Both are found by their shape, and a module where either is not found is left alone (the census line says which are). Not run on a GPU: the normal's space and sign are read, not seen; `RX_VK_RT_GUIDE_SH=0` turns it off.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <map>
#include <set>
#include <vector>

#include "rt_roles_lift.h"

namespace rt_guide_sh {

namespace rr = rt_roles_spirv;
namespace rd = rt_roles_spirv::detail;

struct Found {
    uint32_t albedo[3]{};   // (the shared factor of each output channel's two terms)
    uint32_t normal[3]{};   // (the x, y, z results of the matrix applied to the interpolated normal)
};

namespace detail {
constexpr uint32_t kOpExtInst = 12, kOpLoad = 61, kOpStore = 62, kOpAccessChain = 65, kOpBitcast = 124, kOpCopyObject = 83, kOpFAdd = 129, kOpFMul = 133, kOpSelect = 169, kOpIsNan = 156, kOpVariable = 59;
constexpr uint32_t kFMax = 40, kFma = 50, kNMin = 79, kNMax = 80, kClassOutput = 3;

/// A bit-cast or copy taken off an id
inline uint32_t strip(const rd::Mod& m, uint32_t id) {
    for (int guard = 0; guard < 16; guard++) {
        const uint32_t* b = m.is(id, kOpBitcast);
        if (!b) b = m.is(id, kOpCopyObject);
        if (!b) break;
        id = b[3];
    }
    return id;
}
inline bool is_const(const rd::Mod& m, uint32_t id) { return m.value.count(id) != 0; }
/// The translator's NaN and range guard around a value (Select(IsNan(x), 0, NMin(NMax(x, -1e30), 1e30))) taken off
inline uint32_t unguard(const rd::Mod& m, uint32_t id) {
    for (int guard = 0; guard < 8; guard++) {
        id = strip(m, id);
        if (const uint32_t* s = m.is(id, kOpSelect); s && m.is(s[3], kOpIsNan)) { id = s[5]; continue; }
        const uint32_t* e = m.is(id, kOpExtInst);
        if (e && e[3] == m.glsl && (e[4] == kNMin || e[4] == kNMax) && m.len(static_cast<uint32_t>(m.def_of(id))) == 7) {
            if (is_const(m, e[6]) && !is_const(m, e[5])) { id = e[5]; continue; }
            if (is_const(m, e[5]) && !is_const(m, e[6])) { id = e[6]; continue; }
        }
        break;
    }
    return id;
}
/// A term NMax(0, x) taken to x (the translator's clamp at zero); any other id as it is
inline uint32_t unclamp(const rd::Mod& m, uint32_t id) {
    id = strip(m, id);
    const uint32_t* e = m.is(id, kOpExtInst);
    if (e && e[3] == m.glsl && (e[4] == kNMax || e[4] == kFMax) && m.len(static_cast<uint32_t>(m.def_of(id))) == 7) {
        const auto zero = [&](uint32_t c) { const auto v = m.value.find(c); return v != m.value.end() && v->second == 0u; };
        if (zero(e[5])) return strip(m, e[6]);
        if (zero(e[6])) return strip(m, e[5]);
    }
    return id;
}
/// The nodes of a product (the factors of nested FMul and the products), at most 24
inline void leaves(const rd::Mod& m, uint32_t id, std::set<uint32_t>& out, int depth = 0) {
    id = strip(m, id);
    out.insert(id);   // (every node of the product tree, the products' results too: an albedo that is itself a product of two values is common to both terms as that product and as its factors)
    if (const uint32_t* mul = m.is(id, kOpFMul); mul && depth < 6 && out.size() < 24) leaves(m, mul[3], out, depth + 1), leaves(m, mul[4], out, depth + 1);
}
/// A word of a constant bank loaded as a float: the bank variable and the word's number, false when the id is anything else
inline bool bank_word(const rd::Mod& m, uint32_t id, uint32_t& var, uint32_t& word) {
    id = strip(m, id);
    const uint32_t* l = m.is(id, kOpLoad);
    if (!l) return false;
    const int32_t d = m.def_of(l[3]);
    if (d < 0 || m.op(static_cast<uint32_t>(d)) != kOpAccessChain || m.len(static_cast<uint32_t>(d)) != 6) return false;
    const uint32_t* ac = m.a(static_cast<uint32_t>(d));
    const auto k = m.value.find(ac[5]);
    if (k == m.value.end()) return false;
    var = ac[3], word = k->second;
    return true;
}
}   // namespace detail

/// The albedo and the normal of a module of the harmonics' make (m, c: its module and flow), false when either is not found. `output`: the fragment output variable of location 0
inline bool find(const rd::Mod& m, const rd::Cfg& c, Found& f) {
    using namespace detail;
    // ---- the output variable's channel stores
    uint32_t output = 0;
    for (const auto& [id, loc] : m.location)
        if (loc == 0) {
            const uint32_t* v = m.is(id, kOpVariable);
            if (v && v[3] == kClassOutput) output = id;
        }
    if (!output) return false;
    std::set<uint32_t> shared[3];
    bool have[3] = {false, false, false};
    for (uint32_t i = c.first; i < c.end; i++) {
        if (m.op(i) != kOpStore) continue;
        const uint32_t* st = m.a(i);
        const uint32_t* ac = m.is(st[1], kOpAccessChain);
        if (!ac || m.len(static_cast<uint32_t>(m.def_of(st[1]))) != 5 || ac[3] != output) continue;
        const auto ch = m.value.find(ac[4]);
        if (ch == m.value.end() || ch->second > 2) continue;
        const uint32_t v = unguard(m, st[2]);
        const uint32_t* add = m.is(v, kOpFAdd);
        if (!add) continue;   // (a store of a constant: the discard paths')
        std::set<uint32_t> a, b;
        leaves(m, unclamp(m, add[3]), a), leaves(m, unclamp(m, add[4]), b);
        std::set<uint32_t> common;
        for (const uint32_t x : a)
            if (b.count(x) && !is_const(m, x)) common.insert(x);
        if (common.empty() || have[ch->second]) return false;   // (none, or two stores of the channel that both add: not the make)
        shared[ch->second] = {*common.rbegin()}, have[ch->second] = true;   // (the outermost of them: defined last: a product's own result, not its factors)
    }
    if (!have[0] || !have[1] || !have[2]) return false;
    for (int k = 0; k < 3; k++) f.albedo[k] = *shared[k].begin();

    // ---- the normal: three dot products of one vector with consecutive rows of a bank's words
    struct Dot {
        uint32_t result, var, row;
        uint32_t v[3];   // (the vector: x, y, z)
    };
    std::vector<Dot> dots;
    for (uint32_t i = c.first; i < c.end; i++) {
        if (m.op(i) != kOpExtInst || m.len(i) != 8 || m.a(i)[3] != m.glsl || m.a(i)[4] != kFma) continue;
        const uint32_t* a = m.a(i);
        // Fma(z, c[k + 2], Fma(y, c[k], x * c[k + 1])), the products' factors either way round
        uint32_t zv = 0, var2 = 0, w2 = 0;
        const uint32_t* inner = nullptr;
        for (const int swap : {0, 1}) {
            uint32_t vv = 0, ww = 0;
            const uint32_t word = swap ? a[5] : a[6], other = swap ? a[6] : a[5];
            if (bank_word(m, word, vv, ww) && !bank_word(m, other, vv, ww)) {
                bank_word(m, word, var2, w2);
                zv = strip(m, other);
                inner = m.is(a[7], kOpExtInst);
                break;
            }
        }
        if (!inner || inner[3] != m.glsl || inner[4] != kFma || m.len(static_cast<uint32_t>(m.def_of(a[7]))) != 8) continue;
        uint32_t yv = 0, var1 = 0, w1 = 0;
        const uint32_t* mul = nullptr;
        for (const int swap : {0, 1}) {
            uint32_t vv = 0, ww = 0;
            const uint32_t word = swap ? inner[5] : inner[6], other = swap ? inner[6] : inner[5];
            if (bank_word(m, word, vv, ww) && !bank_word(m, other, vv, ww)) {
                bank_word(m, word, var1, w1);
                yv = strip(m, other);
                mul = m.is(inner[7], kOpFMul);
                break;
            }
        }
        if (!mul) continue;
        uint32_t xv = 0, var0 = 0, w0 = 0;
        for (const int swap : {0, 1}) {
            uint32_t vv = 0, ww = 0;
            const uint32_t word = swap ? mul[4] : mul[3], other = swap ? mul[3] : mul[4];
            if (bank_word(m, word, vv, ww) && !bank_word(m, other, vv, ww)) {
                bank_word(m, word, var0, w0);
                xv = strip(m, other);
                break;
            }
        }
        if (!xv || var0 != var1 || var1 != var2 || w2 != w1 + 2 || w0 != w1 + 1 || xv == yv || yv == zv || xv == zv) continue;
        if (w1 >= 1024) continue;   // (the shadow cascades' and the texture coordinates' matrices are at the far end of the bank: 3164 and on)
        dots.push_back({a[2], var0, w1, {xv, yv, zv}});
    }
    // (two matrices of the bank are applied to unit vectors in these programs: the earlier one is the vertex's, the later one's results are what the harmonics are evaluated with: the group that comes last)
    bool found = false;
    for (const Dot& d0 : dots)
        for (const Dot& d1 : dots)
            if (d1.var == d0.var && d1.row == d0.row + 4 && d1.v[0] == d0.v[0] && d1.v[1] == d0.v[1] && d1.v[2] == d0.v[2])
                for (const Dot& d2 : dots)
                    if (d2.var == d0.var && d2.row == d0.row + 8 && d2.v[0] == d0.v[0] && d2.v[1] == d0.v[1] && d2.v[2] == d0.v[2] && (!found || d0.result > f.normal[0])) {
                        f.normal[0] = d0.result, f.normal[1] = d1.result, f.normal[2] = d2.result;
                        found = true;
                    }
    return found;
}

}   // namespace rt_guide_sh
