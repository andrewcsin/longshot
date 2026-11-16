// The live "Ray tracing: view" selector (docs/ray-tracing.md): the Graphics tab's row and its key step, while the game runs,
// through one part's own debug picture at a time (Off, AO, Sun shadows, GI, Reflections), for a developer to check the
// parts apart. The state is the row's value (vk_menu.h opts.rt_view, never saved); the parts ask name() where they read their
// debug setting. Nothing of Vulkan here, so that tests/test_rt_views.py can build and run these rules without the game.
//
// A view is a part's picture that exists already (RX_VK_RT_DEBUG=ao, shadow, gi, refl); to add one (a lamp or DI picture) add a
// line to kViews and its part to ViewPart, and ask name() in that part.
#pragma once

#include <cstdlib>
#include <cstring>

namespace mkwvk::rt {

/// The parts that draw a debug picture, as the ones that ask name(): the mask pass (AO and sun shadows), GI, the reflections
enum ViewPart : int { kViewPartNone = -1, kViewPartMask, kViewPartGI, kViewPartRefl };

/// The selector's views in stepping order. bit: the part's RX_VK_RT bit, which must be on (vk_rt.h mode()); debug: the name
/// RX_VK_RT_DEBUG gives that part's picture
enum RtView : int { kViewOff, kViewAO, kViewShadow, kViewGI, kViewRefl, kViewCount };

struct ViewInfo {
    const char* label;
    const char* debug;
    int bit;
    int part;
};

inline const ViewInfo& view_info(int view) {
    static const ViewInfo kViews[kViewCount] = {
        {"Off", "", 0, kViewPartNone},
        {"AO", "ao", 1, kViewPartMask},
        {"Sun shadows", "shadow", 2, kViewPartMask},
        {"GI", "gi", 4, kViewPartGI},
        {"Reflections", "refl", 8, kViewPartRefl},
    };
    return kViews[view >= 0 && view < kViewCount ? view : 0];
}

/// Whether a view can be shown: Off always; the others when their part is on (parts: rt::mode(), the bits of RX_VK_RT) and,
/// for the reflections, when the build of their lookup that stores the pictures is linked (it is chosen at the start)
inline bool view_available(int view, int parts, bool refl_linked) {
    if (view <= kViewOff || view >= kViewCount) return view == kViewOff;
    if ((parts & view_info(view).bit) == 0) return false;
    return view_info(view).part != kViewPartRefl || refl_linked;
}

/// The key: the next view after the current one that can be shown, Off after the last (and with no part on: Off)
inline int next_view(int current, int parts, bool refl_linked) {
    const int from = current >= 0 && current < kViewCount ? current : kViewOff;
    for (int i = 1; i <= kViewCount; i++) {
        const int v = (from + i) % kViewCount;
        if (view_available(v, parts, refl_linked)) return v;
    }
    return kViewOff;
}

/// The row after the menu moved it (or the parts changed): a value that cannot be shown goes on in the direction it moved
/// (seen: the value before), to the next that can
inline int settle_view(int row, int seen, int parts, bool refl_linked) {
    int v = row >= 0 && row < kViewCount ? row : kViewOff;
    const int step = v < seen ? kViewCount - 1 : 1;   // (down: one back, in a ring of kViewCount)
    for (int i = 0; i < kViewCount && !view_available(v, parts, refl_linked); i++) v = (v + step) % kViewCount;
    return v;
}

/// The view RX_VK_RT_DEBUG names (a debug name of the table), else Off. Anything else it names is no view of the selector
inline int view_from_debug(const char* name) {
    if (!name || !*name) return kViewOff;
    for (int v = kViewAO; v < kViewCount; v++)
        if (!std::strcmp(name, view_info(v).debug)) return v;
    return kViewOff;
}

/// A switch's value as the game's switches read it: unset, empty, 0, false, off and no are off
inline bool switch_is_on(const char* value) {
    if (!value) return false;
    static const char* const off[] = {"", "0", "false", "off", "no"};
    for (const char* o : off)
        if (!std::strcmp(value, o)) return false;
    return true;
}

/// Whether the reflections' picture-storing build of the lookup is linked at the start: RX_VK_RT_VIEWS=1 asks for it, and a
/// RX_VK_RT_DEBUG naming a reflection view (they all begin with "refl") does as it always has. views_switch is what the
/// reflections' own start reads
inline bool refl_views_linked(const char* views_switch, const char* debug_name) {
    return switch_is_on(views_switch) || (debug_name && !std::strncmp(debug_name, "refl", 4));
}
inline bool views_switch() {
    static const bool on = switch_is_on(std::getenv("RX_VK_RT_VIEWS"));
    return on;
}
inline bool refl_views_linked() {
    static const bool linked = refl_views_linked(std::getenv("RX_VK_RT_VIEWS"), std::getenv("RX_VK_RT_DEBUG"));
    return linked;
}

/// The selector's state, one frame at a time (tick, at the present) and as the parts ask it (name)
struct ViewSelector {
    struct Result {
        int view = kViewOff;      // the row's value to keep
        bool changed = false;     // the view shown is not the one before: log it
        bool skipped_refl = false;  // true once: the reflections are on and their views are not linked, so the key skips them
    };

    /// Once a frame. row: the row's value; parts: rt::mode(); shown: the Ray tracing: show row; env: RX_VK_RT_DEBUG. The first
    /// call starts from env when it names one of the views that can be shown
    Result tick(int row, int parts, bool refl_linked, bool shown, const char* env) {
        Result r;
        if (!seeded_) {
            seeded_ = true;
            const int named = view_from_debug(env);
            if (named != kViewOff && view_available(named, parts, refl_linked)) row = named;
        }
        r.view = settle_view(row, seen_, parts, refl_linked);
        r.changed = r.view != seen_;
        if (r.changed) touched_ = true;
        seen_ = r.view;
        shown_ = shown;
        if (!told_refl_ && (parts & view_info(kViewRefl).bit) != 0 && !refl_linked) told_refl_ = r.skipped_refl = true;
        return r;
    }

    /// The debug picture a part shows: nullptr while the selector was never used (the part keeps what the environment or its
    /// control file says), else its own picture's name when the view is its, "" (none) when it is another's or Off, and "" for
    /// every part while the Ray tracing: show row says the game's own picture
    const char* name(int part) const {
        if (!touched_) return nullptr;
        if (!shown_) return "";
        const ViewInfo& v = view_info(seen_);
        return v.part == part ? v.debug : "";
    }

    int seen() const { return seen_; }

private:
    int seen_ = kViewOff;
    bool seeded_ = false, touched_ = false, shown_ = true, told_refl_ = false;
};

inline ViewSelector& view_selector() {
    static ViewSelector s;
    return s;
}

/// The view to show at a part's read of its debug setting: its own picture's name, "" for none, nullptr to leave it alone
inline const char* view_name(int part) { return view_selector().name(part); }

/// Once a frame at the present (vk_menu.cpp): the row settled, the change logged
void views_present();

}  // namespace mkwvk::rt
