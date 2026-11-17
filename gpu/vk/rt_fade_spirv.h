// SPDX-License-Identifier: GPL-3.0-or-later
// What a cut-out program discards beyond its texture's alpha (docs/ray-tracing.md, "Cut-outs that fade out"): the fragment stage's SPIR-V read once into a small record, and run on the numbers a draw gives it. A scan of the
// program cache found, besides the plain alpha test (`alpha < c5[108]`), cut-out programs whose discard also reads a fade of the material block (words of blocks 3, 4, 5 and 6), the fragment's place relative to the
// camera (the input at location 2: with the camera's own place in c4[16..18] it gives the world place), the pixel's place (a Bayer pattern) or a noise, so that a model the game fades in or out by distance is drawn, in part
// or not at all, where the scene's bake sees only the texture. decode() reads a module and says which words and inputs the discard depends on; share() runs the discard on a draw's words at chosen places and says how
// much of the model it throws away, 0 (all drawn) to 1 (nothing drawn). The alpha texture (the one whose `.a` the program reads) is taken as 1 everywhere, so that the share is what the extra terms discard; any
// other texture sample is a random number in [0, 1). A module with an instruction this does not run, a loop, a call, or a discard that depends on an input it has no value for (a mesh stage's per-card word) is
// "not decoded" and the scene leaves it as it was. Nothing of Vulkan here (tests/test_rt_fadeout.cpp builds it, on modules glslang makes from text of ours).
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace mkwvk::rt_fade_spirv {

enum class Why : uint8_t { kOk, kNotSpirv, kNoMain, kOp, kType, kLoop, kNoDiscard, kNoAlpha, kInput, kCount };
inline const char* why_text(Why w) {
    static const char* const t[] = {"decoded", "not SPIR-V", "no entry point", "an instruction not run here", "a type not run here (16-bit floats, 64-bit)", "a loop", "no discard", "no term beyond the alpha test",
                                    "the discard depends on an input with no value here"};
    return t[static_cast<size_t>(w)];
}

/// What decode() found. ok false: the program is left as it was (why says why)
struct Decoded {
    bool ok = false;
    Why why = Why::kNotSpirv;
    uint32_t detail = 0;                          // (the opcode for kOp)
    bool alpha_ref = false;                       // (c5[108] feeds a discard)
    bool fragcoord = false, rel_pos = false;      // (the discard reads the pixel's place / the input at location 2)
    bool noise = false;                           // (a sample that is not the alpha texture feeds the discard)
    std::vector<uint32_t> assumed;                // (the vertex inputs, by location, the discard reads: a program that reads one is not decoded, kInput)
    std::vector<std::pair<uint32_t, uint32_t>> words;   // (the constant block words the discard reads, other than c5[108]: block, word)
    bool extra() const { return !words.empty() || fragcoord || rel_pos || noise; }
    std::string text() const {   // (the notebook's form: c5[213] c3[8] ... in_attr2 FragCoord noise)
        std::string s;
        char b[32];
        for (const auto& w : words) std::snprintf(b, sizeof b, "%sc%u[%u]", s.empty() ? "" : " ", w.first, w.second), s += b;
        if (rel_pos) s += std::string(s.empty() ? "" : " ") + "in_attr2";
        if (fragcoord) s += std::string(s.empty() ? "" : " ") + "FragCoord";
        if (noise) s += std::string(s.empty() ? "" : " ") + "noise";
        for (const uint32_t a : assumed) std::snprintf(b, sizeof b, "%sin_attr%u?", s.empty() ? "" : " ", a), s += b;
        return s.empty() ? "alpha only" : s;
    }
    struct Module;
    std::shared_ptr<const Module> m;
};

struct Inst {
    uint32_t op = 0, ty = 0, res = 0;
    std::vector<uint32_t> ops;
};
struct Type {
    enum K : uint8_t { kNone, kBool, kInt, kFloat, kVec, kStruct, kArray, kPtr, kImage, kSampled, kVoid } k = kNone;
    uint32_t width = 0, n = 0, comp = 0, pointee = 0, storage = 0;
    bool sign = false;
};
struct Var {
    uint32_t storage = 0, type = 0, location = ~0u, builtin = ~0u, block = ~0u;   // (block: the constant block's number from its name "c<n>")
};
struct Block {
    uint32_t label = 0, begin = 0, end = 0;   // (instruction indices: [begin, end))
};

struct Decoded::Module {
    std::vector<Inst> insts;
    std::unordered_map<uint32_t, Type> types;
    std::unordered_map<uint32_t, Var> vars;
    std::unordered_map<uint32_t, uint32_t> def;       // (id -> index of its instruction)
    std::unordered_map<uint32_t, std::array<uint32_t, 4>> consts;
    std::vector<Block> blocks;
    std::unordered_map<uint32_t, uint32_t> block_of;  // (label id -> index in blocks)
    std::set<uint32_t> alpha_samples;                  // (the samples whose alpha the test reads)
    std::vector<char> reach, slice;                    // (per block: a discard can follow; per instruction: it decides a branch the discard depends on)
    uint32_t bound = 0;
};

namespace detail {

inline uint32_t as_bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
inline float as_float(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

constexpr uint32_t kBlockSet = 1u;   // (marker only)

/// The operand positions of an instruction that name values (ids)
inline std::vector<size_t> id_operands(const Inst& n) {
    std::vector<size_t> r;
    const size_t c = n.ops.size();
    switch (n.op) {
    case 81: r.push_back(0); break;                                   // CompositeExtract: the composite, then literal indices
    case 79: r = {0, 1}; break;                                       // VectorShuffle
    case 12:                                                          // ExtInst: set, literal instruction, then values
        for (size_t i = 2; i < c; i++) r.push_back(i);
        break;
    case 245:                                                         // Phi: (value, parent) pairs
        for (size_t i = 0; i < c; i += 2) r.push_back(i);
        break;
    case 87: case 88: r = {0, 1}; break;                              // ImageSample*: the sampled image, the coordinate (the image operands that follow are not read)
    default:
        for (size_t i = 0; i < c; i++) r.push_back(i);
    }
    return r;
}

}  // namespace detail

inline Decoded decode(const uint32_t* w, size_t nwords);

/// A draw's numbers: the constant block words as the draw's block has them (bits), by block number and word
struct Env {
    std::function<uint32_t(uint32_t block, uint32_t word)> uniform;
};

namespace detail {

struct V {
    uint32_t c[4]{};
};

struct Runner {
    const Decoded::Module& M;
    const Env& env;
    std::vector<V> val;
    uint64_t seed;
    float frag[4]{}, rel[4]{};
    Runner(const Decoded::Module& m, const Env& e, uint64_t s) : M(m), env(e), val(m.bound), seed(s) {
        for (const auto& kv : m.vars) val[kv.first].c[0] = kv.first, val[kv.first].c[1] = ~0u;   // (a pointer: the variable, and no component named yet)
    }

    float rnd() {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<float>((seed >> 40) & 0xffffffu) / 16777216.0f;
    }
    uint32_t mask_of(uint32_t ty) const {
        const auto it = M.types.find(ty);
        return it != M.types.end() && it->second.k == Type::kInt && it->second.width < 32 ? (1u << it->second.width) - 1u : 0xffffffffu;
    }
    uint32_t ncomp(uint32_t ty) const {
        const auto it = M.types.find(ty);
        return it != M.types.end() && it->second.k == Type::kVec ? it->second.n : 1u;
    }
    uint32_t comp_type(uint32_t ty) const {
        const auto it = M.types.find(ty);
        return it != M.types.end() && it->second.k == Type::kVec ? it->second.comp : ty;
    }
    bool is_sint(uint32_t ty) const {
        const auto it = M.types.find(comp_type(ty));
        return it != M.types.end() && it->second.k == Type::kInt && it->second.sign;
    }
    uint32_t width_of(uint32_t ty) const {
        const auto it = M.types.find(comp_type(ty));
        return it != M.types.end() ? it->second.width : 32;
    }
    V get(uint32_t id) const {
        const auto k = M.consts.find(id);
        if (k != M.consts.end()) {
            V v;
            for (int i = 0; i < 4; i++) v.c[i] = k->second[static_cast<size_t>(i)];
            return v;
        }
        return id < val.size() ? val[id] : V{};
    }

    /// Runs the module's main; true: a discard ran
    bool run() {
        uint32_t cur = 0, prev = ~0u;
        uint64_t steps = 0;
        while (cur < M.blocks.size() && steps < 400000) {
            const Block& b = M.blocks[cur];
            // (phis first, all from the values before the block)
            std::vector<std::pair<uint32_t, V>> phis;
            uint32_t i = b.begin + 1;   // (past the label)
            for (; i < b.end && M.insts[i].op == 245; i++) {
                const Inst& n = M.insts[i];
                if (!M.slice[i]) continue;
                V pick;
                for (size_t k = 0; k + 1 < n.ops.size(); k += 2)
                    if (n.ops[k + 1] == prev || (prev == ~0u && k == 0)) pick = get(n.ops[k]);
                phis.push_back({n.res, pick});
            }
            for (const auto& p : phis) val[p.first] = p.second;
            uint32_t next = ~0u;
            for (; i < b.end; i++, steps++) {
                const Inst& n = M.insts[i];
                switch (n.op) {
                case 5380: case 252: return true;   // (DemoteToHelperInvocation, Kill)
                case 253: return false;
                case 249: next = M.block_of.at(n.ops[0]); break;
                case 250: next = M.block_of.at(get(n.ops[0]).c[0] ? n.ops[1] : n.ops[2]); break;
                case 247: case 248: break;
                default:
                    if (M.slice[i]) step(n);
                }
                if (next != ~0u) break;
            }
            if (next == ~0u || !M.reach[next]) return false;
            prev = b.label, cur = next;
        }
        return false;
    }

    /// One instruction of the slice: the value it makes (an op not run here makes 0)
    void step(const Inst& n) {
        V r;
        const bool done = memory(n, r) || arith(n, r) || logic(n, r) || ext_inst(n, r);
        (void)done;
        if (n.res && n.res < val.size()) val[n.res] = r;
    }

    /// A load, an access chain, a texture sample
    bool memory(const Inst& n, V& r) {
        const uint32_t nc = n.res ? ncomp(n.ty) : 1u;
        [[maybe_unused]] const auto A = [&](size_t k) { return get(n.ops[k]); };
        [[maybe_unused]] const auto F = [&](const V& v, uint32_t i) { return as_float(v.c[i]); };
        [[maybe_unused]] const auto each = [&](auto&& fn) {
            for (uint32_t i = 0; i < nc; i++) fn(i);
        };
        [[maybe_unused]] const uint32_t m = n.res ? mask_of(comp_type(n.ty)) : 0xffffffffu;
        switch (n.op) {
        case 61: {   // Load
            const V p = A(0);
            const auto vi = M.vars.find(p.c[0]);
            if (vi == M.vars.end()) break;
            const Var& var = vi->second;
            if (var.storage == 1) {   // Input: a whole vector, or the component the access chain named (c[1], ~0u: all)
                const float* src = var.builtin == 15 ? frag : (var.location == 2 ? rel : nullptr);
                for (uint32_t i = 0; i < nc; i++) r.c[i] = as_bits(src ? src[p.c[1] == ~0u ? i : p.c[1]] : 1.0f);
            } else if (var.storage == 2) {   // a constant block: element c[1] of the array (u32, f32 or a pair of words)
                const uint32_t per = nc == 2 ? 2u : 1u;
                for (uint32_t i = 0; i < nc; i++) r.c[i] = env.uniform(var.block, p.c[1] * per + i);
            } else if (var.storage == 0) {   // a texture: its identity travels in c[0]
                r.c[0] = p.c[0];
            }
            break;
        }
        case 65: case 66: {   // AccessChain: a variable, then (a block: member 0, element) or (an input vector: component)
            const V base = A(0);
            const auto vi = M.vars.find(base.c[0]);
            r.c[0] = base.c[0], r.c[1] = ~0u;
            if (vi != M.vars.end() && vi->second.storage == 2 && n.ops.size() >= 3) r.c[1] = A(2).c[0];
            else if (vi != M.vars.end() && n.ops.size() >= 2) r.c[1] = A(1).c[0];
            break;
        }
        case 87: case 88: {
            const bool alpha = M.alpha_samples.count(n.res) != 0;
            for (uint32_t i = 0; i < 4; i++) r.c[i] = as_bits(alpha ? 1.0f : rnd());
            break;
        }
        default: return false;
        }
        return true;
    }

    /// Arithmetic, bit operations and conversions
    bool arith(const Inst& n, V& r) {
        const uint32_t nc = n.res ? ncomp(n.ty) : 1u;
        [[maybe_unused]] const auto A = [&](size_t k) { return get(n.ops[k]); };
        [[maybe_unused]] const auto F = [&](const V& v, uint32_t i) { return as_float(v.c[i]); };
        [[maybe_unused]] const auto each = [&](auto&& fn) {
            for (uint32_t i = 0; i < nc; i++) fn(i);
        };
        [[maybe_unused]] const uint32_t m = n.res ? mask_of(comp_type(n.ty)) : 0xffffffffu;
        switch (n.op) {
        case 148: {   // Dot
            const uint32_t k = ncomp(M.insts[M.def.at(n.ops[0])].ty);
            float a = 0;
            for (uint32_t i = 0; i < k; i++) a += F(A(0), i) * F(A(1), i);
            r.c[0] = as_bits(a);
            break;
        }
        case 79: {   // VectorShuffle (the parts are vectors or scalars of at most 4 components)
            const uint32_t k0 = ncomp(M.insts[M.def.at(n.ops[0])].ty);
            for (uint32_t i = 0; i < nc; i++) {
                const uint32_t ix = n.ops[2 + i];
                r.c[i] = ix < k0 ? A(0).c[ix] : A(1).c[ix - k0];
            }
            break;
        }
        case 80: for (uint32_t i = 0; i < nc; i++) r.c[i] = A(i).c[0]; break;   // CompositeConstruct (scalars; a vector's parts are not met in these modules)
        case 81: r.c[0] = A(0).c[n.ops[1]]; break;
        case 83: r = A(0); break;
        case 124: r = A(0); r.c[0] &= m; break;
        case 126: each([&](uint32_t i) { r.c[i] = (0u - A(0).c[i]) & m; }); break;
        case 127: each([&](uint32_t i) { r.c[i] = as_bits(-F(A(0), i)); }); break;
        case 128: each([&](uint32_t i) { r.c[i] = (A(0).c[i] + A(1).c[i]) & m; }); break;
        case 129: each([&](uint32_t i) { r.c[i] = as_bits(F(A(0), i) + F(A(1), i)); }); break;
        case 130: each([&](uint32_t i) { r.c[i] = (A(0).c[i] - A(1).c[i]) & m; }); break;
        case 131: each([&](uint32_t i) { r.c[i] = as_bits(F(A(0), i) - F(A(1), i)); }); break;
        case 132: each([&](uint32_t i) { r.c[i] = (A(0).c[i] * A(1).c[i]) & m; }); break;
        case 133: each([&](uint32_t i) { r.c[i] = as_bits(F(A(0), i) * F(A(1), i)); }); break;
        case 134: each([&](uint32_t i) { r.c[i] = A(1).c[i] ? A(0).c[i] / A(1).c[i] : 0u; }); break;
        case 136: each([&](uint32_t i) { r.c[i] = as_bits(F(A(0), i) / F(A(1), i)); }); break;
        case 137: each([&](uint32_t i) { r.c[i] = A(1).c[i] ? A(0).c[i] % A(1).c[i] : 0u; }); break;
        case 140: each([&](uint32_t i) { r.c[i] = as_bits(std::fmod(F(A(0), i), F(A(1), i))); }); break;
        case 141: each([&](uint32_t i) { const float a = F(A(0), i), b = F(A(1), i); r.c[i] = as_bits(a - b * std::floor(a / b)); }); break;
        case 142: each([&](uint32_t i) { r.c[i] = as_bits(F(A(0), i) * F(A(1), 0)); }); break;
        case 194: each([&](uint32_t i) { r.c[i] = A(1).c[i] >= 32 ? 0u : A(0).c[i] >> A(1).c[i]; }); break;
        case 195: each([&](uint32_t i) { r.c[i] = static_cast<uint32_t>(static_cast<int32_t>(A(0).c[i]) >> (A(1).c[i] & 31)) & m; }); break;
        case 196: each([&](uint32_t i) { r.c[i] = A(1).c[i] >= 32 ? 0u : (A(0).c[i] << A(1).c[i]) & m; }); break;
        case 197: each([&](uint32_t i) { r.c[i] = A(0).c[i] | A(1).c[i]; }); break;
        case 198: each([&](uint32_t i) { r.c[i] = A(0).c[i] ^ A(1).c[i]; }); break;
        case 199: each([&](uint32_t i) { r.c[i] = A(0).c[i] & A(1).c[i]; }); break;
        case 200: each([&](uint32_t i) { r.c[i] = ~A(0).c[i] & m; }); break;
        case 203: {
            const uint32_t off = A(1).c[0], cnt = A(2).c[0];
            r.c[0] = cnt >= 32 ? A(0).c[0] >> off : (off >= 32 ? 0u : (A(0).c[0] >> off) & ((1u << cnt) - 1u));
            break;
        }
        case 109: each([&](uint32_t i) { const float f = F(A(0), i); r.c[i] = std::isnan(f) || f <= 0 ? 0u : f >= 4294967040.0f ? 0xffffffffu : static_cast<uint32_t>(f); r.c[i] &= m; }); break;
        case 110: each([&](uint32_t i) { const float f = F(A(0), i); r.c[i] = std::isnan(f) ? 0u : static_cast<uint32_t>(static_cast<int32_t>(f < -2147483648.0f ? -2147483648.0f : f > 2147483520.0f ? 2147483520.0f : f)); }); break;
        case 111: each([&](uint32_t i) { r.c[i] = as_bits(static_cast<float>(static_cast<int32_t>(A(0).c[i]))); }); break;
        case 112: each([&](uint32_t i) { r.c[i] = as_bits(static_cast<float>(A(0).c[i])); }); break;
        case 113: each([&](uint32_t i) { r.c[i] = A(0).c[i] & m; }); break;
        case 114: each([&](uint32_t i) {
            const uint32_t w0 = width_of(M.insts[M.def.at(n.ops[0])].ty);
            const uint32_t v = A(0).c[i];
            r.c[i] = (w0 < 32 && (v >> (w0 - 1)) & 1u ? v | ~((1u << w0) - 1u) : v) & m;
        }); break;
        default: return false;
        }
        return true;
    }

    /// Comparisons, logic and select
    bool logic(const Inst& n, V& r) {
        const uint32_t nc = n.res ? ncomp(n.ty) : 1u;
        [[maybe_unused]] const auto A = [&](size_t k) { return get(n.ops[k]); };
        [[maybe_unused]] const auto F = [&](const V& v, uint32_t i) { return as_float(v.c[i]); };
        [[maybe_unused]] const auto each = [&](auto&& fn) {
            for (uint32_t i = 0; i < nc; i++) fn(i);
        };
        [[maybe_unused]] const uint32_t m = n.res ? mask_of(comp_type(n.ty)) : 0xffffffffu;
        switch (n.op) {
        case 156: r.c[0] = std::isnan(F(A(0), 0)) ? 1u : 0u; break;
        case 157: r.c[0] = std::isinf(F(A(0), 0)) ? 1u : 0u; break;
        case 164: r.c[0] = (A(0).c[0] != 0) == (A(1).c[0] != 0); break;
        case 165: r.c[0] = (A(0).c[0] != 0) != (A(1).c[0] != 0); break;
        case 166: r.c[0] = A(0).c[0] || A(1).c[0]; break;
        case 167: r.c[0] = A(0).c[0] && A(1).c[0]; break;
        case 168: r.c[0] = !A(0).c[0]; break;
        case 169: each([&](uint32_t i) { r.c[i] = A(0).c[ncomp(n.ty) > 1 && ncomp(M.insts[M.def.at(n.ops[0])].ty) > 1 ? i : 0] ? A(1).c[i] : A(2).c[i]; }); break;
        case 170: r.c[0] = A(0).c[0] == A(1).c[0]; break;
        case 171: r.c[0] = A(0).c[0] != A(1).c[0]; break;
        case 172: r.c[0] = A(0).c[0] > A(1).c[0]; break;
        case 174: r.c[0] = A(0).c[0] >= A(1).c[0]; break;
        case 176: r.c[0] = A(0).c[0] < A(1).c[0]; break;
        case 178: r.c[0] = A(0).c[0] <= A(1).c[0]; break;
        case 173: r.c[0] = static_cast<int32_t>(A(0).c[0]) > static_cast<int32_t>(A(1).c[0]); break;
        case 175: r.c[0] = static_cast<int32_t>(A(0).c[0]) >= static_cast<int32_t>(A(1).c[0]); break;
        case 177: r.c[0] = static_cast<int32_t>(A(0).c[0]) < static_cast<int32_t>(A(1).c[0]); break;
        case 179: r.c[0] = static_cast<int32_t>(A(0).c[0]) <= static_cast<int32_t>(A(1).c[0]); break;
        case 180: case 181: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189: case 190: case 191: {
            const float a = F(A(0), 0), b = F(A(1), 0);
            const bool un = n.op % 2 == 1, nan = std::isnan(a) || std::isnan(b);   // (181, 183, ... are the unordered forms)
            bool t = false;
            switch (n.op) {
            case 180: case 181: t = a == b; break;
            case 182: case 183: t = a != b; break;
            case 184: case 185: t = a < b; break;
            case 186: case 187: t = a > b; break;
            case 188: case 189: t = a <= b; break;
            default: t = a >= b;
            }
            r.c[0] = nan ? (un ? 1u : 0u) : (t ? 1u : 0u);
            if (n.op == 183) r.c[0] = nan ? 1u : (a != b);
            if (n.op == 182) r.c[0] = nan ? 0u : (a != b);
            break;
        }
        default: return false;
        }
        return true;
    }

    /// The GLSL.std.450 instructions of the list
    bool ext_inst(const Inst& n, V& r) {
        const uint32_t nc = n.res ? ncomp(n.ty) : 1u;
        [[maybe_unused]] const auto A = [&](size_t k) { return get(n.ops[k]); };
        [[maybe_unused]] const auto F = [&](const V& v, uint32_t i) { return as_float(v.c[i]); };
        [[maybe_unused]] const auto each = [&](auto&& fn) {
            for (uint32_t i = 0; i < nc; i++) fn(i);
        };
        [[maybe_unused]] const uint32_t m = n.res ? mask_of(comp_type(n.ty)) : 0xffffffffu;
        switch (n.op) {
        case 12: {
            const uint32_t e = n.ops[1];
            const auto f1 = [&](auto&& fn) { each([&](uint32_t i) { r.c[i] = as_bits(fn(F(A(2), i))); }); };
            switch (e) {
            case 2: f1([](float x) { return std::nearbyint(x); }); break;
            case 3: f1([](float x) { return std::trunc(x); }); break;
            case 4: f1([](float x) { return std::fabs(x); }); break;
            case 8: f1([](float x) { return std::floor(x); }); break;
            case 9: f1([](float x) { return std::ceil(x); }); break;
            case 10: f1([](float x) { return x - std::floor(x); }); break;
            case 13: f1([](float x) { return std::sin(x); }); break;
            case 14: f1([](float x) { return std::cos(x); }); break;
            case 27: f1([](float x) { return std::exp(x); }); break;
            case 28: f1([](float x) { return std::log(x); }); break;
            case 29: f1([](float x) { return std::exp2(x); }); break;
            case 30: f1([](float x) { return std::log2(x); }); break;
            case 31: f1([](float x) { return std::sqrt(x); }); break;
            case 32: f1([](float x) { return 1.0f / std::sqrt(x); }); break;
            case 66: case 67: {   // Length, Distance
                const bool dist = e == 67;
                const uint32_t k = ncomp(M.insts[M.def.at(n.ops[2])].ty);
                float a = 0;
                for (uint32_t i = 0; i < k; i++) {
                    const float x = dist ? F(A(2), i) - F(A(3), i) : F(A(2), i);
                    a += x * x;
                }
                r.c[0] = as_bits(std::sqrt(a));
                break;
            }
            case 26: each([&](uint32_t i) { r.c[i] = as_bits(std::pow(F(A(2), i), F(A(3), i))); }); break;
            case 37: each([&](uint32_t i) { const float a = F(A(2), i), b = F(A(3), i); r.c[i] = as_bits(b < a ? b : a); }); break;
            case 40: each([&](uint32_t i) { const float a = F(A(2), i), b = F(A(3), i); r.c[i] = as_bits(b > a ? b : a); }); break;
            case 79: each([&](uint32_t i) { const float a = F(A(2), i), b = F(A(3), i); r.c[i] = as_bits(std::isnan(a) ? b : std::isnan(b) ? a : (b < a ? b : a)); }); break;
            case 80: each([&](uint32_t i) { const float a = F(A(2), i), b = F(A(3), i); r.c[i] = as_bits(std::isnan(a) ? b : std::isnan(b) ? a : (b > a ? b : a)); }); break;
            case 43: each([&](uint32_t i) { const float x = F(A(2), i), lo = F(A(3), i), hi = F(A(4), i); r.c[i] = as_bits(x < lo ? lo : x > hi ? hi : x); }); break;
            case 50: each([&](uint32_t i) { r.c[i] = as_bits(std::fma(F(A(2), i), F(A(3), i), F(A(4), i))); }); break;
            case 38: each([&](uint32_t i) { r.c[i] = A(2).c[i] < A(3).c[i] ? A(2).c[i] : A(3).c[i]; }); break;
            case 41: each([&](uint32_t i) { r.c[i] = A(2).c[i] > A(3).c[i] ? A(2).c[i] : A(3).c[i]; }); break;
            case 39: each([&](uint32_t i) { r.c[i] = static_cast<int32_t>(A(2).c[i]) < static_cast<int32_t>(A(3).c[i]) ? A(2).c[i] : A(3).c[i]; }); break;
            case 42: each([&](uint32_t i) { r.c[i] = static_cast<int32_t>(A(2).c[i]) > static_cast<int32_t>(A(3).c[i]) ? A(2).c[i] : A(3).c[i]; }); break;
            default: break;
            }
            break;
        }
        default: return false;
        }
        return true;
    }

};

inline bool supported(uint32_t op, uint32_t ext) {
    static const std::set<uint32_t> ok = {61, 62, 65, 66, 80, 81, 83, 124, 126, 127, 128, 129, 130, 131, 132, 133, 134, 136, 137, 140, 141, 142, 156, 157, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175, 176,
                                          177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190, 191, 194, 195, 196, 197, 198, 199, 200, 203, 109, 110, 111, 112, 113, 114, 87, 88,
                                          245, 247, 248, 249, 250, 252, 253, 5380, 86, 12, 148, 79};
    static const std::set<uint32_t> okext = {66, 67, 2, 3, 4, 8, 9, 10, 13, 14, 26, 27, 28, 29, 30, 31, 32, 37, 38, 39, 40, 41, 42, 43, 50, 79, 80};
    return op == 12 ? okext.count(ext) != 0 : ok.count(op) != 0;
}

}  // namespace detail

inline Decoded decode(const uint32_t* w, size_t nwords) {
    using namespace detail;
    Decoded d;
    auto M = std::make_shared<Decoded::Module>();
    if (nwords < 6 || w[0] != 0x07230203u) return d;
    M->bound = w[3];
    std::unordered_map<uint32_t, std::string> names;
    std::unordered_map<uint32_t, uint32_t> location, builtin;
    uint32_t entry = 0;
    for (size_t i = 5; i < nwords;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffffu;
        if (!wc || i + wc > nwords) return d;
        Inst n;
        n.op = op;
        std::vector<uint32_t> v(w + i + 1, w + i + wc);
        const bool has_res = (op >= 19 && op <= 33 && op != 32 + 100) || (op >= 41 && op <= 46) || op == 59 || op == 54 || (op >= 61 && op <= 66) || (op >= 77 && op <= 116) || (op >= 124 && op <= 211) ||
                             op == 245 || op == 248 || op == 12 || op == 11 || op == 7 || op == 5381 || op == 86;
        const bool has_ty = (op == 43 || op == 44 || op == 41 || op == 42 || op == 46 || op == 59 || op == 54 || (op >= 61 && op <= 68) || (op >= 77 && op <= 116) || (op >= 124 && op <= 211) || op == 245 ||
                             op == 12 || op == 86);
        size_t at = 0;
        if (op == 15 && v.size() >= 2) entry = v[1];
        if (op == 5 && !v.empty()) {
            std::string s;
            for (size_t k = 1; k < v.size(); k++)
                for (int b = 0; b < 4; b++) {
                    const char ch = static_cast<char>((v[k] >> (8 * b)) & 0xff);
                    if (!ch) { k = v.size(); break; }
                    s += ch;
                }
            names[v[0]] = s;
        }
        if (op == 71 && v.size() >= 3) {   // Decorate target, decoration, value
            if (v[1] == 30) location[v[0]] = v[2];
            if (v[1] == 11) builtin[v[0]] = v[2];
        }
        if (has_ty && !v.empty()) n.ty = v[at++];
        if (has_res && at < v.size()) n.res = v[at++];
        n.ops.assign(v.begin() + static_cast<ptrdiff_t>(at), v.end());
        if (op == 19) M->types[n.res].k = Type::kVoid;
        else if (op == 20) M->types[n.res].k = Type::kBool;
        else if (op == 21) M->types[n.res] = Type{Type::kInt, n.ops[0], 0, 0, 0, 0, n.ops[1] != 0};
        else if (op == 22) M->types[n.res] = Type{Type::kFloat, n.ops[0], 0, 0, 0, 0, false};
        else if (op == 23) M->types[n.res] = Type{Type::kVec, 0, n.ops[1], n.ops[0], 0, 0, false};
        else if (op == 28 || op == 29 || op == 30) M->types[n.res].k = op == 30 ? Type::kStruct : Type::kArray;
        else if (op == 32) M->types[n.res] = Type{Type::kPtr, 0, 0, 0, n.ops[1], n.ops[0], false};
        else if (op == 25) M->types[n.res].k = Type::kImage;
        else if (op == 27) M->types[n.res].k = Type::kSampled;
        if (op == 59) {
            Var var;
            var.storage = n.ops[0], var.type = n.ty;
            M->vars[n.res] = var;
        }
        if (n.res) M->def[n.res] = static_cast<uint32_t>(M->insts.size());
        M->insts.push_back(std::move(n));
        i += wc;
    }
    for (auto& kv : M->vars) {
        if (location.count(kv.first)) kv.second.location = location[kv.first];
        if (builtin.count(kv.first)) kv.second.builtin = builtin[kv.first];
        const std::string& nm = names[kv.first];
        if (kv.second.location == ~0u && nm.compare(0, 7, "in_attr") == 0) kv.second.location = static_cast<uint32_t>(std::atoi(nm.c_str() + 7));
        if (kv.second.storage == 2 && nm.size() >= 2 && nm[0] == 'c' && nm[1] >= '0' && nm[1] <= '9') kv.second.block = static_cast<uint32_t>(std::atoi(nm.c_str() + 1));
    }
    // constants
    for (const Inst& n : M->insts) {
        if (n.op == 43 && !n.ops.empty()) M->consts[n.res] = {n.ops[0], 0, 0, 0};
        else if (n.op == 41) M->consts[n.res] = {1, 0, 0, 0};
        else if (n.op == 42 || n.op == 46) M->consts[n.res] = {0, 0, 0, 0};
        else if (n.op == 44) {
            std::array<uint32_t, 4> c{};
            for (size_t k = 0; k < n.ops.size() && k < 4; k++) {
                const auto it = M->consts.find(n.ops[k]);
                c[k] = it != M->consts.end() ? it->second[0] : 0;
            }
            M->consts[n.res] = c;
        }
    }
    // the entry's function: the blocks of the function whose id the entry point names
    size_t fi = M->insts.size();
    for (size_t i = 0; i < M->insts.size(); i++)
        if (M->insts[i].op == 54 && M->insts[i].res == entry) fi = i;
    if (fi == M->insts.size()) {
        d.why = Why::kNoMain;
        return d;
    }
    Block cur;
    bool in_block = false;
    uint32_t discards = 0;
    for (size_t i = fi + 1; i < M->insts.size() && M->insts[i].op != 56; i++) {
        const Inst& n = M->insts[i];
        if (n.op == 248) {
            cur = Block{n.res, static_cast<uint32_t>(i), 0};
            in_block = true;
        } else if (in_block && (n.op == 249 || n.op == 250 || n.op == 251 || n.op == 253 || n.op == 252 || n.op == 255 || n.op == 254)) {
            cur.end = static_cast<uint32_t>(i + 1);
            M->block_of[cur.label] = static_cast<uint32_t>(M->blocks.size());
            M->blocks.push_back(cur);
            in_block = false;
        }
        if (n.op == 5380 || n.op == 252) discards++;
    }
    if (!discards || M->blocks.empty()) {
        d.why = discards ? Why::kNoMain : Why::kNoDiscard;
        return d;
    }
    // the blocks a discard can be reached from, and what decides which way they go: only those are run
    const size_t nb = M->blocks.size();
    M->reach.assign(nb, 0);
    for (size_t b = 0; b < nb; b++)
        for (uint32_t i = M->blocks[b].begin; i < M->blocks[b].end; i++)
            if (M->insts[i].op == 5380 || M->insts[i].op == 252) M->reach[b] = 1;
    for (bool grew = true; grew;) {
        grew = false;
        for (size_t b = 0; b < nb; b++) {
            if (M->reach[b]) continue;
            const Inst& t = M->insts[M->blocks[b].end - 1];
            const auto hit = [&](uint32_t label) { return M->block_of.count(label) && M->reach[M->block_of[label]]; };
            if ((t.op == 249 && hit(t.ops[0])) || (t.op == 250 && (hit(t.ops[1]) || hit(t.ops[2])))) M->reach[b] = 1, grew = true;
        }
    }
    M->slice.assign(M->insts.size(), 0);
    std::vector<uint32_t> stack;
    for (size_t b = 0; b < nb; b++) {
        if (!M->reach[b]) continue;
        const Inst& t = M->insts[M->blocks[b].end - 1];
        for (uint32_t i = M->blocks[b].begin; i < M->blocks[b].end; i++)
            if (M->insts[i].op == 246) {
                d.why = Why::kLoop;
                return d;
            }
        if (t.op == 251) {
            d.why = Why::kOp, d.detail = 251;
            return d;
        }
        if (t.op == 250) stack.push_back(t.ops[0]);
    }
    std::set<std::pair<uint32_t, uint32_t>> words;
    std::set<uint32_t> assumed;
    std::vector<uint32_t> alpha_loads, samples;
    bool frag = false, rel = false, other = false;
    uint32_t other_detail = 0, bad_detail = 0;
    Why bad = Why::kOk;
    while (!stack.empty()) {
        const uint32_t id = stack.back();
        stack.pop_back();
        if (!M->def.count(id)) continue;
        const uint32_t at = M->def[id];
        const Inst& n = M->insts[at];
        if (M->slice[at]) continue;
        M->slice[at] = 1;
        if (n.op == 43 || n.op == 41 || n.op == 42 || n.op == 44 || n.op == 46 || n.op == 59) continue;
        if (n.ty && M->types.count(n.ty)) {
            const Type& t = M->types[n.ty];
            const Type& c = t.k == Type::kVec ? M->types[t.comp] : t;
            if ((c.k == Type::kFloat && c.width != 32) || (c.k == Type::kInt && c.width > 32)) {
                if (bad == Why::kOk) bad = Why::kType;   // (the walk goes on: what the discard reads is told for a program that is not run, too)
                continue;
            }
        }
        if (!supported(n.op, n.op == 12 && n.ops.size() >= 2 ? n.ops[1] : 0)) {
            if (bad == Why::kOk) bad = Why::kOp, bad_detail = n.op == 12 && n.ops.size() >= 2 ? 1000 + n.ops[1] : n.op;
            continue;
        }
        if (n.op == 87 || n.op == 88) {
            samples.push_back(id);
            continue;
        }
        if (n.op == 61 && !n.ops.empty()) {   // a load: its base variable and the constant index of its access chain
            uint32_t base = n.ops[0], index = ~0u;
            bool dynamic = false;
            while (M->def.count(base) && (M->insts[M->def[base]].op == 65 || M->insts[M->def[base]].op == 66)) {
                const Inst& a = M->insts[M->def[base]];
                const size_t ix = a.ops.size() >= 3 ? 2 : 1;
                if (ix < a.ops.size() && M->consts.count(a.ops[ix])) index = M->consts[a.ops[ix]][0];
                else dynamic = true;
                M->slice[M->def[base]] = 1;
                for (const uint32_t o : a.ops) stack.push_back(o);
                base = a.ops[0];
            }
            const auto vi = M->vars.find(base);
            if (vi == M->vars.end()) {
                other = true, other_detail = 3000000;
                continue;
            }
            const Var& var = vi->second;
            if (dynamic) index = ~0u;
            if (var.storage == 2) {
                if (var.block == 5 && index == 108) alpha_loads.push_back(id);
                else if (var.block != ~0u && index != ~0u) words.insert({var.block, index});
                else other = true, other_detail = 2000000 + (var.block == ~0u ? 999 : var.block) * 1000 + (index == ~0u ? 999 : index);
            } else if (var.storage == 1) {
                if (var.builtin == 15) frag = frag || index == ~0u || index < 2;
                else if (var.location == 2) rel = true;
                else if (var.location != ~0u) assumed.insert(var.location);
                else other = true, other_detail = 1000000;
            } else if (var.storage != 0) {
                other = true, other_detail = 4000000 + var.storage;
            }
            stack.push_back(n.ops[0]);
            continue;
        }
        for (const size_t k : id_operands(n))
            if (k < n.ops.size()) stack.push_back(n.ops[k]);
    }
    // the alpha test's own samples: those that reach the instruction that has c5[108] for an operand
    std::set<uint32_t> alpha_samples;
    if (!alpha_loads.empty()) {
        std::set<uint32_t> loads(alpha_loads.begin(), alpha_loads.end());
        const std::set<uint32_t> sample_set(samples.begin(), samples.end());
        for (const Inst& n : M->insts) {
            if (!n.res || !M->slice[M->def[n.res]] || n.op == 61 || n.op == 245) continue;
            bool has = false;
            for (const size_t k : id_operands(n))
                if (k < n.ops.size() && loads.count(n.ops[k])) has = true;
            if (!has) continue;
            std::vector<uint32_t> st;
            std::set<uint32_t> seen;
            for (const size_t k : id_operands(n))
                if (k < n.ops.size() && !loads.count(n.ops[k])) st.push_back(n.ops[k]);
            while (!st.empty()) {
                const uint32_t id = st.back();
                st.pop_back();
                if (!seen.insert(id).second || !M->def.count(id)) continue;
                const Inst& m = M->insts[M->def[id]];
                if (sample_set.count(id)) {
                    alpha_samples.insert(id);
                    continue;
                }
                if (m.op == 61) continue;
                for (const size_t k : id_operands(m))
                    if (k < m.ops.size()) st.push_back(m.ops[k]);
            }
        }
    }
    if (alpha_loads.empty()) {   // (no c5[108]: an alpha test against a constant reads the sample's alpha, a noise its red)
        for (const uint32_t smp : samples) {
            bool alpha_only = false, other_comp = false;
            for (size_t i = 0; i < M->insts.size(); i++) {
                const Inst& n = M->insts[i];
                if (!M->slice[i] || n.op != 81 || n.ops.size() != 2 || n.ops[0] != smp) continue;
                (n.ops[1] == 3 ? alpha_only : other_comp) = true;
            }
            if (alpha_only && !other_comp) alpha_samples.insert(smp);
        }
    }
    bool noise = false;
    for (const uint32_t s : samples)
        if (!alpha_samples.count(s)) noise = true;
    M->alpha_samples = alpha_samples;
    d.alpha_ref = !alpha_loads.empty(), d.fragcoord = frag, d.rel_pos = rel, d.noise = noise;
    d.words.assign(words.begin(), words.end());
    d.assumed.assign(assumed.begin(), assumed.end());
    d.m = M;
    if (!d.extra() && (alpha_loads.empty() || alpha_samples.empty())) {   // (an alpha test of c5[108] with nothing beside it, or no alpha test and no term: nothing to read; a dither of the pixel's place has no alpha test, and is read)
        d.why = Why::kNoAlpha;
        return d;
    }
    if (bad != Why::kOk) {
        d.why = bad, d.detail = bad_detail;
        return d;
    }
    if (other || !assumed.empty()) {   // (a vertex input is the model's own, per vertex: no value for the whole model, and a guess could leave a model out that is drawn)
        d.why = Why::kInput, d.detail = other ? other_detail : 1000000 + *assumed.begin();
        return d;
    }
    d.ok = true, d.why = Why::kOk;
    return d;
}

/// The share of a model a draw discards beyond its texture's alpha, 0 (all drawn) to 1 (nothing drawn), at one place: `rel` the fragment's place relative to the camera (the input at location 2), the pixels the 4 x 4
/// squares of the Bayer pattern far from any screen window, `trials` noise draws a pixel. A program that is not decoded, or has nothing extra, is 0
inline float share_at(const Decoded& d, const Env& env, const float rel[3], uint32_t trials = 2, uint64_t seed = 1) {
    if (!d.ok || !d.m || !d.extra()) return 0.0f;
    detail::Runner run(*d.m, env, seed);
    uint32_t gone = 0, all = 0;
    for (uint32_t j = 0; j < 4; j++)
        for (uint32_t i = 0; i < 4; i++)
            for (uint32_t t = 0; t < trials; t++) {
                run.frag[0] = 131072.5f + static_cast<float>(i), run.frag[1] = 131072.5f + static_cast<float>(j), run.frag[2] = 0.5f, run.frag[3] = 1.0f;
                run.rel[0] = rel[0], run.rel[1] = rel[1], run.rel[2] = rel[2], run.rel[3] = 1.0f;
                gone += run.run() ? 1u : 0u, all++;
            }
    return static_cast<float>(gone) / static_cast<float>(all);
}

}  // namespace mkwvk::rt_fade_spirv
