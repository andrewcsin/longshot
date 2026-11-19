// The map editor's look: the right mouse button held over the picture turns the free camera (host/display.c does the capture, MkwVkHost.editor_look; the keys and
// the mouse's motion reach the camera through nn_hid.c's stick). This is the hold's state machine, pure (tests/test_editor_look.cpp): a press over the picture asks
// the host for a look, a press over the panel (or with the pointer gone) does not, the host ends the look at the button's release, and no pick is made for a click while
// one is asked or under way. No Vulkan, no ImGui.
#pragma once

namespace mkwvk::editor_look {

struct Input {
    bool editor_on = false;
    bool right_pressed = false;   // the right button went down since the last frame
    bool pointer_have = false;    // the cursor is over the window
    bool over_panel = false;      // ImGui wants the mouse: the cursor is over the panel or another editor window
    bool host_looking = false;    // the host's look is under way (the mouse captured, the right button held)
};

enum class Action { kNone, kAsk };

struct State {
    bool asked = false;      // the host was asked and has not taken it yet
    bool looking = false;    // the host says a look is under way
    int waited = 0;          // frames since the ask
};

constexpr int kFramesToWait = 12;   // the host ignores an ask whose button is already up: the editor stops waiting after these

inline Action step(State* s, const Input& in) {
    if (!in.editor_on) return *s = State{}, Action::kNone;
    if (in.host_looking) return s->looking = true, s->asked = false, s->waited = 0, Action::kNone;
    if (s->looking) s->looking = false;   // (the button was let go: the host ended it)
    if (s->asked && ++s->waited > kFramesToWait) s->asked = false, s->waited = 0;
    if (!s->asked && in.right_pressed && in.pointer_have && !in.over_panel) return s->asked = true, s->waited = 0, Action::kAsk;
    return Action::kNone;
}

/// A click of the left button reaches the editor's picking only when no look is asked or under way
inline bool picking_allowed(const State& s) { return !s.asked && !s.looking; }

/// Whether a camera key (W, A, S, D, the arrows, E, Q, R) moves the camera: not while a text field of the panel has the keyboard
inline bool camera_key_allowed(bool text_field_has_keyboard) { return !text_field_has_keyboard; }

}  // namespace mkwvk::editor_look
