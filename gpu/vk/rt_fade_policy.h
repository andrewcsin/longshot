// SPDX-License-Identifier: GPL-3.0-or-later
// A cut-out's alpha reference as the game draws with it (docs/ray-tracing.md, "Cut-outs that fade out"): the fragment stages of the cut family (the depth-only programs of the pre-pass and the cascades, read from
// their SPIR-V: 060f95b97897c523, d4c156cb4503b850 and the 5c1aa67aea93a84f family) discard where `alpha < c5[108]`, the material block's word at byte 0x1b0, and read nothing else that fades: no dither by
// screen position, no distance term, no second texture. So the only channel a draw has to fade a cut-out in or out is that word. The scene took it only where it lay in (0, 1], and any other word
// (a fade-out that raises the reference past the alpha's largest value, 1) was taken as 0.5: a model the game draws nothing of stood as the texture's silhouette at alpha 0.5. Here the word is read as the game reads
// it. Nothing of Vulkan here (tests/test_rt_fade.cpp builds it).
#pragma once

#include <cmath>

namespace mkwvk::rt_fade {

constexpr float kStep = 1.0f / 64.0f;   // (a reference between 0 and 1 is taken to this step: a fade passes through at most 64 values, each a set of baked bits, not one for every float the game's clock gives)
constexpr float kHidden = 2.0f;         // (the reference of a draw that shows nothing: no alpha reaches it, so no bit is set; the instance is taken by no ray)

struct Rule {
    float used = 0.5f;   // (the reference the bits and the exact test are made with)
    bool known = false;  // (the word is the draw's: false keeps the cut's own default, 0.5)
    bool hidden = false; // (the game draws none of this model: no alpha is at or over the word)
};

/// The game's discard is `alpha < word` (a NaN word discards nothing: the comparison is unordered, `FUnordGreaterThanEqual` keeps). on false: the old rule, a word in (0, 1] as it is and any other 0.5
inline Rule rule_of(float word, bool on) {
    Rule r;
    if (!on) {
        if (word > 0.0f && word <= 1.0f) r.used = word, r.known = true;
        return r;
    }
    r.known = true;
    if (!(word > 0.0f)) {   // (0, under it, or NaN: every alpha passes, the model is whole)
        r.used = 0.0f;
    } else if (word > 1.0f) {   // (past the largest alpha: nothing passes; inf is the same)
        r.used = kHidden, r.hidden = true;
    } else {
        const float q = std::round(word / kStep) * kStep;
        r.used = q < kStep ? kStep : q;
    }
    return r;
}

/// A reference the scene noted, as the status line counts it: 0 under or at zero (whole), 1 in (0, 0.5), 2 at 0.5, 3 in (0.5, 1], 4 over 1 (left out), 5 not a number
inline int bucket_of(float word) {
    if (std::isnan(word)) return 5;
    if (word <= 0.0f) return 0;
    if (word > 1.0f) return 4;
    if (word == 0.5f) return 2;
    return word < 0.5f ? 1 : 3;
}

}  // namespace mkwvk::rt_fade
