#pragma once
#include "dlss_nr_settings.h"

namespace mkwvk::dlss_nr {
// An ephemeral comparison never writes the persistent requested enable flag.
struct Comparison {
    bool active = false, on = false, was_held = false;
    void enter(bool requested) { active = true; on = requested; was_held = false; }
    void leave() { active = false; }
    void toggle() { if (active) on = !on; }
    void shortcut(bool held, bool pressed, bool hold_mode) {
        if (active && !hold_mode && !was_held && (held || pressed)) toggle();
        was_held = held;
    }
    int override_for(bool held, bool hold_mode) const { return !active ? -1 : on && !(hold_mode && held) ? 1 : 0; }
};
} // namespace mkwvk::dlss_nr
