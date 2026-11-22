// (longshot, #1482) The image count of a fresh swapchain: one made for a window's image held and never given back.
//
// A swapchain made with the one before handed over (oldSwapchain) at the same size and image count took over its held
// image on AMD's Windows driver (RX 9070 XT, 26.10.1): the new one's first image was held again at once, with the game in
// front, and only F11, through a 1280x720 swapchain, brought the picture back. A fresh one is made with the one before
// let go first and asks for another image count than it had, so no image of it can be handed on. Header-only, no Vulkan:
// tests/test_swapchain_fresh.py runs it.
#pragma once
#include <cstdint>

/// The image count a fresh swapchain asks for, where `want` is what create_swapchain would ask for, `had` the images the
/// one before had (0: none), and `least`, `most` the surface's minImageCount and maxImageCount (0: no most). Another count
/// than `had`: `want` when it already differs, else one more, or one fewer where the surface allows no more
inline uint32_t fresh_image_count(uint32_t want, uint32_t had, uint32_t least, uint32_t most) {
    if (!had || want != had) return want;
    if (!most || had < most) return had + 1;
    return had > least ? had - 1 : want;   // (a surface with one count only: nothing else to ask for)
}
