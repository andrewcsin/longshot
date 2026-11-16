// The live "ray tracing shown" switch (docs/ray-tracing.md): the Graphics tab's Ray tracing: show row and its hotkey flip, while the
// game runs, between the ray-traced picture and the game's own, for comparing them by eye. The state is the row's value
// (vk_menu.h opts.rt_shown: 1 shown, the default at every start, never saved); each part asks hidden(). Nothing of Vulkan here,
// so that tests/test_rt_toggle.py can build and run these rules without the game.
//
// Hidden is the game's own picture where a part is on: the mask part does not write its traced values into the light mask (the
// game's own SSAO and shadows stay), the lit programs sample the black texel (global illumination) and look the environment up as
// the game does (reflections), as the control files' "off" words do. The acceleration structures keep being built.
#pragma once

namespace mkwvk::rt {

/// Whether the game's own picture is shown: a part is on (parts: rt::mode(), the bits of RX_VK_RT) and the row says hidden.
/// With no part on there is nothing to hide: false, so the switch changes and costs nothing
inline bool hidden(int parts, int shown) { return parts != 0 && shown == 0; }

/// The row's value after the hotkey: flipped when a part is on, as it was when none is (no part: the key does nothing)
inline int flipped(int parts, int shown) { return parts == 0 ? shown : shown ? 0 : 1; }

/// For the log: the row's value, once a frame. True when it is not the one seen at the call before (shown, before the first)
inline bool changed(int shown) {
    static int seen = 1;
    const bool differs = (shown != 0) != (seen != 0);
    seen = shown;
    return differs;
}

}  // namespace mkwvk::rt
