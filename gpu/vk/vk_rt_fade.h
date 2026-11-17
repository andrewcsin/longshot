// The cut-outs' alpha reference and the status line that counts it (rt_fade_policy.h, docs/ray-tracing.md "Cut-outs that fade out"). RX_VK_RT_ALPHA_FADE=0|1 (default 1) and the control file's `fade=0|1`
// (vk_rt_alphax.h) say whether the word is read as the game reads it (1) or as before (0).
#pragma once

#include "rt_fade_policy.h"

namespace mkwvk::rt::fade {

/// A cut-out's note read the word at c5[108] (a draw whose block has it): counted, and the rule that applies. Called by cut_note for each draw
rt_fade::Rule note(float word);
/// The frame's top level was made: every 600 frames the line says how many notes had a word in each range
void tick();

}  // namespace mkwvk::rt::fade
