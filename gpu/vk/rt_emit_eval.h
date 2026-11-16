// SPDX-License-Identifier: GPL-3.0-or-later
// E folded with a draw's own words (rt_emit_spirv.h finds E): the colour a draw's emission would have, with what the draw does not decide
// taken as 1 and said so. Nothing of Vulkan here: the words come through a function, so the run-time census (vk_rt_emit.cpp) and the
// tests give them in their own way.
#pragma once

#include <cstring>
#include <functional>
#include <unordered_map>

#include "rt_emit_types.h"

namespace rt_emit_spirv {

/// What a draw gives a program: the words of its constant blocks (false: the block is not bound or the word is past its used size)
using WordReader = std::function<bool(uint32_t block, uint32_t word, uint32_t* bits)>;

struct Folded {
    float v[3] = {0, 0, 0};          // (E's colour, per channel)
    uint32_t assumed_textures = 0;   // (texture channels taken as `texture_value`: the mask's own mean is not known here)
    uint32_t assumed_vertex = 0;     // (per-vertex data or varyings taken as `vertex_value`)
    uint32_t assumed_pixel = 0;      // (the fragment position, derivatives, storage words and the like taken as 0)
    uint32_t missing_words = 0;      // (words the draw did not give: taken as 0)
    bool exact = false;              // (nothing was assumed: E's value is the colour of the draw)
    float alpha = 1.0f;              // (the output's alpha, for a blend's weight: 1 when the program has no alpha that is not a literal)
    bool alpha_exact = true;         // (nothing was assumed in the alpha either)
};

struct Folder {
    const rr::Roles& r;
    const WordReader& words;
    float texture_value = 1.0f, vertex_value = 1.0f;
    Folded out;
    std::unordered_map<uint32_t, float> memo;

    Folder(const rr::Roles& roles, const WordReader& w) : r(roles), words(w) {}

    float word(uint32_t block, uint32_t index) {
        uint32_t bits = 0;
        if (words(block, index, &bits)) return rr::detail::as_float(bits);
        out.missing_words++;
        return 0.0f;
    }
    float go(uint32_t i, int depth = 0) {
        if (i == kNone || depth > 1500) return 0.0f;
        const auto k = memo.find(i);
        if (k != memo.end()) return k->second;
        const float v = eval(i, depth);
        memo[i] = v;
        return v;
    }
    float eval(uint32_t i, int depth) {
        const rr::Node& n = r.nodes[i];
        switch (n.kind) {
        case rr::Kind::kLit: return rr::detail::as_float(n.word);
        case rr::Kind::kConst: return word(n.block, n.word);
        case rr::Kind::kConstAt: return word(n.block, rr::detail::as_bits(go(n.a, depth + 1)));
        case rr::Kind::kSample: out.assumed_textures++; return texture_value;
        case rr::Kind::kVarying: case rr::Kind::kVertex: out.assumed_vertex++; return vertex_value;
        case rr::Kind::kOp: {
            const float a = n.a != kNone ? go(n.a, depth + 1) : 0.0f;
            if (n.op == rr::Op::kSelect) return a != 0.0f ? go(n.b, depth + 1) : go(n.c, depth + 1);
            return rr::detail::apply(n.op, n.bits, a, n.b != kNone ? go(n.b, depth + 1) : 0.0f, n.c != kNone ? go(n.c, depth + 1) : 0.0f);
        }
        default: out.assumed_pixel++; return 0.0f;
        }
    }
};

/// E's colour for a draw whose words `words` gives
inline Folded fold(const Emission& e, const WordReader& words, float texture_value = 1.0f, float vertex_value = 1.0f) {
    Folder f(e.roles, words);
    f.texture_value = texture_value, f.vertex_value = vertex_value;
    for (int c = 0; c < 3; c++) {
        const float v = f.go(e.colour[c]);
        f.out.v[c] = v == v ? v : 0.0f;
    }
    f.out.exact = !f.out.assumed_textures && !f.out.assumed_vertex && !f.out.assumed_pixel && !f.out.missing_words;
    if (e.alpha != kNone) {
        const Folded before = f.out;
        const float a = f.go(e.alpha);
        f.out.alpha = a == a ? a : 1.0f;
        f.out.alpha_exact = f.out.assumed_textures == before.assumed_textures && f.out.assumed_vertex == before.assumed_vertex &&
                            f.out.assumed_pixel == before.assumed_pixel && f.out.missing_words == before.missing_words;
        f.out.assumed_textures = before.assumed_textures, f.out.assumed_vertex = before.assumed_vertex;   // (the colour's counts are the line's)
        f.out.assumed_pixel = before.assumed_pixel, f.out.missing_words = before.missing_words;
    }
    return f.out;
}

}   // namespace rt_emit_spirv
