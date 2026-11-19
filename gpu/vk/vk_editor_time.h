// The map editor's time of day, the pure part: FROZEN BY DEFAULT while the editor is on, at the last time the user set with the slider (kept for the session) and 12:00 when none was
// ever set; the host sets it through the game's own setter once a second while frozen (host/hos_main.c editor_time_tick). Leaving the editor releases it: nothing more is applied and the
// clock runs on from where it was. tests/test_editor_time.cpp.
#pragma once

#include <cstdio>
#include <string>

namespace mkwvk::editor_time {

constexpr int kDefaultMinutes = 12 * 60;   // 12:00: the time held when none was ever set
constexpr int kDayMinutes = 24 * 60;

struct State {
    bool freeze = true;       // the checkbox: frozen by default while the editor is on
    int minutes = -1;         // the last time set with the slider, minutes since midnight (-1: none was set)
    bool on = false;          // the editor is on
};

/// The time held: the last one set, else 12:00
inline int held_minutes(const State& s) { return s.minutes >= 0 && s.minutes < kDayMinutes ? s.minutes : kDefaultMinutes; }
inline int held_seconds(const State& s) { return held_minutes(s) * 60; }

inline std::string hhmm(int minutes) {
    char t[16];
    std::snprintf(t, sizeof t, "%02d:%02d", (minutes / 60) % 24, minutes % 60);
    return t;
}

/// One call to the host (editor_time): what to ask and what to say
struct Call {
    bool make = false;
    int freeze = 0, seconds = 0, apply_now = 0;
    std::string line;   // the log line, "" for none
};

/// The editor was entered: with the freeze on, the held time is applied at once and then held
inline Call on_enter(State* s) {
    s->on = true;
    Call c;
    if (!s->freeze) return c.line = "editor: time of day not frozen (the Freeze time box is off): the clock runs", c;
    c.make = true, c.freeze = 1, c.seconds = held_seconds(*s), c.apply_now = 1;
    c.line = "editor: time of day frozen at " + hhmm(held_minutes(*s)) + (s->minutes >= 0 ? " (the last time set with the slider)" : " (no time was set: 12:00)") + "; the clock runs on from there when the editor is left";
    return c;
}

/// The editor was left: nothing is applied any more, the clock runs on from the time it has
inline Call on_leave(State* s) {
    const bool was = s->on && s->freeze;
    s->on = false;
    Call c;
    if (was) c.make = true, c.freeze = 0, c.seconds = held_seconds(*s), c.apply_now = 0, c.line = "editor: time of day released: the clock runs on from where it is";
    return c;
}

/// The Freeze time box changed
inline Call on_freeze_changed(State* s, bool freeze) {
    s->freeze = freeze;
    Call c;
    if (!s->on) return c;
    c.make = true, c.freeze = freeze, c.seconds = held_seconds(*s), c.apply_now = freeze;
    c.line = freeze ? "editor: time of day frozen at " + hhmm(held_minutes(*s)) : "editor: time of day released: the clock runs on";
    return c;
}

/// The slider moved to `minutes`: the time is set at once (frozen or not) and kept
inline Call on_slider(State* s, int minutes) {
    if (minutes < 0) minutes = 0;
    if (minutes >= kDayMinutes) minutes = kDayMinutes - 1;
    s->minutes = minutes;
    Call c;
    if (!s->on) return c;
    c.make = true, c.freeze = s->freeze, c.seconds = minutes * 60, c.apply_now = 1;
    return c;
}

/// What the Freeze time box tells in its tooltip: what it does and what it costs
inline const char* freeze_tooltip() {
    return "Holds the game's clock at the time on the slider while the editor is on, so the light does not move while you edit. "
           "The game's own time setter is called once a second; its only visible cost is that the sky is set again every second. "
           "When you leave the editor the clock runs on from where it is.";
}

}  // namespace mkwvk::editor_time
