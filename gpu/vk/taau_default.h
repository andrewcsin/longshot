/* (longshot) Which of OoT's gameplay upscale networks the FXAA stand-in takes when RX_VK_TAAU_KEYS is not set
   (vk_draw.cpp taau_key, taau_stand_in; shaders/taau_upscale.comp). No Vulkan, no menu: tests/test_taau_default.py checks it.

   - The 3/4 network (fd029a317a9a4b94) wherever the matrix multiplies run in software: there it cost most of a frame on AMD's
     cards (Longshot issue 52). Where RX_VK_NO_F16 leaves the networks out, as before.
   - The full-size pass (9dc98871eb7fc101: the 3D at 100% of the output, or the game's dynamic size, made into the picture,
     anti-aliased) only when asked for, RX_VK_TAAU_FULL_SIZE=1, and only where the multiplies run in software: a picture trade
     the player chooses. The network reads the scene's colour alone (no depth, no motion, no history), as the FXAA stand-in
     does; in software one profiled Steam Deck frame at 1280x800 spent 8.95 ms of its 44.7 ms in it, and its pipeline took
     about 15 s to compile at the first start.
   - While Native HDR's PsychoV35 tone mapper is on, taau_key leaves the full-size pass to the network even so: its picture is
     RGBA16F there, which the stand-in does not write. An explicit RX_VK_TAAU_KEYS is taken as it is. */
#pragma once

#include <cstdint>

namespace mkwvk::taau_default {

constexpr uint64_t kTaau = 0xfd029a317a9a4b94ull;
constexpr uint64_t kFullSize = 0x9dc98871eb7fc101ull;

struct Gpu {
    bool mma_software = false;   // (vk_coopmat.cpp: no cooperative matrices of the console's shape)
    bool no_f16 = false;         // (RX_VK_NO_F16: vk_shader.cpp leaves every network out)
};

/// Whether the stand-in takes the full-size pass: asked for (RX_VK_TAAU_FULL_SIZE), and the multiplies in software
inline bool full_size(const Gpu& g, bool asked) { return g.mma_software && !g.no_f16 && asked; }

/// The key prefixes taau_key matches, "-" for none
inline const char* keys(const Gpu& g, bool full_size_asked) {
    if (full_size(g, full_size_asked)) return "fd029a317a9a4b94,9dc98871eb7fc101";
    return g.mma_software || g.no_f16 ? "fd029a317a9a4b94" : "-";
}

}  // namespace mkwvk::taau_default
