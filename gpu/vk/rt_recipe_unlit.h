// SPDX-License-Identifier: GPL-3.0-or-later
// The colour of an UNLIT program as a recipe (docs/ray-tracing.md, Textured hits, "The recipe at a hit"). A lit program has its base colour found in the lighting
// loop's diffuse accumulators (rt_roles_spirv.h's roles_find). A program with no lighting loop (a sign, a sky card, glowing glass, a flame) outputs its surface's colour
// itself, and the emission analysis (rt_emit_spirv.h, not changed here) already lifts that output: Emission::colour is the whole output tree of an unlit program. This
// puts that tree where the base colour's is, in the same Roles container, with the coordinates of its textures classified, so that rt_recipe_fold.h folds it with the
// draw's words and the hit shader runs it like any other residual. Nothing of Vulkan here.
//
// What is taken as it is: the tree's per-pixel terms (a fog factor, a depth fade, a screen-space buffer) are replaced by their neutral values by the fold, as in a lit
// program's base colour, and the residual is flagged approximate then. What is not looked at: the blend the draw is made with, and the output's alpha.
#pragma once

#include <vector>

#include "rt_emit_spirv.h"

namespace rt_recipe_unlit {

namespace rs = rt_roles_spirv;
namespace re = rt_emit_spirv;

/// The samples a tree of nodes reads (indices in Roles::samples, once each)
inline std::vector<uint32_t> samples_of(const rs::Roles& r, const uint32_t roots[3]) {
    std::vector<uint32_t> out, todo;
    std::vector<char> seen(r.nodes.size(), 0), got(r.samples.size(), 0);
    for (int c = 0; c < 3; c++)
        if (roots[c] != rs::kNone) todo.push_back(roots[c]);
    while (!todo.empty()) {
        const uint32_t i = todo.back();
        todo.pop_back();
        if (i >= r.nodes.size() || seen[i]) continue;
        seen[i] = 1;
        const rs::Node& n = r.nodes[i];
        if (n.kind == rs::Kind::kSample && n.word < got.size() && !got[n.word]) got[n.word] = 1, out.push_back(n.word);
        if (n.kind == rs::Kind::kOp || n.kind == rs::Kind::kConstAt)
            for (const uint32_t k : {n.a, n.b, n.c})
                if (k != rs::kNone) todo.push_back(k);
    }
    return out;
}

/// Reads an unlit fragment program's output colour as a base colour. kFound: `out` is the recipe (albedo: the output's three channels). Else the reason: kNoLoop for a
/// program that is not unlit (a lit one is roles_find's), or the emission analysis's own refusal, or kCoordinate
inline rs::Reason find(const uint32_t* frag, size_t frag_words, const uint32_t* vert, size_t vert_words, rs::Roles& out) {
    re::Emission e;
    const re::Verdict v = re::emit_find(frag, frag_words, vert, vert_words, e);
    if (v == re::Verdict::kRefused) return e.why != rs::Reason::kFound ? e.why : rs::Reason::kBroken;
    if (v != re::Verdict::kUnlit) return rs::Reason::kNoLoop;
    out = std::move(e.roles);
    for (int c = 0; c < 3; c++) out.albedo[c] = e.colour[c];
    out.channels_known = true;   // (the output's red, green and blue are the attachment's own)
    return rs::coordinate_forms(out, samples_of(out, out.albedo));
}

}   // namespace rt_recipe_unlit
