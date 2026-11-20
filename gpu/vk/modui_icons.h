// (longshot) Script mods' UI: the built-in icons (Icon's name, gpu/vk/modui_snapshot.h MKWVK_UI_ICON_*) as vector shapes in a
// 24 x 24 box, apart from drawing (vk_modui.cpp turns them into ImGui's draw list) so that the game-free tests draw every
// icon with a stand-in (tests/test_modui_layout.py). Plain geometry made here: no game art, no font.
#pragma once

namespace mkwvk::modui {

constexpr float kIconBox = 24;   // (the box the shapes are in: (0, 0) its top-left, y down)

/// What an icon is drawn with, in the icon's own 24 x 24 units: one colour, the Icon's
struct IconSink {
    virtual ~IconSink() = default;
    /// A shape filled: xy holds n points (x, y), a simple polygon (concave allowed), closed
    virtual void fill(const float* xy, int n) = 0;
    /// A line through n points, of width w; closed: back to the first
    virtual void stroke(const float* xy, int n, bool closed, float w) = 0;
    /// A filled circle, and a circle's outline of width w
    virtual void disc(float cx, float cy, float r) = 0;
    virtual void ring(float cx, float cy, float r, float w) = 0;
};

/// Icon `icon` (MKWVK_UI_ICON_*) as shapes into sink; false for a number that is no icon (nothing drawn)
bool icon_shapes(int icon, IconSink& sink);

}  // namespace mkwvk::modui
