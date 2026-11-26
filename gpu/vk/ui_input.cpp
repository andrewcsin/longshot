// (longshot) The mods' UI's input shared with the old mods' UI (ui_input.h).
#include "ui_input.h"

namespace mkwvk {
namespace {
// (the pointer as read this present (one read clears its presses): -1 not read, 0 read and not over the window, 1 read)
int pointer_read = -1;
MkwVkPointer pointer_seen{};
bool (*old_focus_fn)() = nullptr;
}  // namespace

void ui_input_begin(bool (*old_focus)()) {
    pointer_read = -1;
    old_focus_fn = old_focus;
}
void ui_input_pointer_note(int got, const MkwVkPointer& ptr) { pointer_read = got, pointer_seen = ptr; }
int ui_input_pointer_read(MkwVkPointer* out) {
    if (pointer_read >= 0 && out) *out = pointer_seen;
    return pointer_read;
}
bool ui_input_old_focus() { return old_focus_fn && old_focus_fn(); }

}  // namespace mkwvk
