// (longshot) The mods' UI's input shared with the old mods' UI (vk_modui.cpp) while both run, on the thread that presents:
// MkwVkHost.pointer read once a present (its read clears its presses: both UIs see the same ones), and whether an old window
// has the focus (MKW_UI2_IN_OLD_FOCUS: it keeps the input). With no old UI calling ui_input_begin, nothing is read before
// ui2_tick (it reads the pointer itself, vk_ui2.cpp) and no old window has the focus.
#pragma once

#include "vk_api.h"   // (MkwVkPointer)

namespace mkwvk {

/// Once a present, before the pointer is read (modui_tick, first): not read yet this present; old_focus answers
/// ui_input_old_focus from now on (nullptr: no old window has the focus)
void ui_input_begin(bool (*old_focus)());
/// The pointer as read this present (got: MkwVkHost.pointer's answer, 1 or 0), for ui_input_pointer_read
void ui_input_pointer_note(int got, const MkwVkPointer& ptr);
/// The pointer as read this present: -1 not read (the caller reads it then), 0 read and not over the window, 1 read, into *out
int ui_input_pointer_read(MkwVkPointer* out);
/// A window of the old mods' UI has the focus (passInput or not; UI2's not counted)
bool ui_input_old_focus();

}  // namespace mkwvk
