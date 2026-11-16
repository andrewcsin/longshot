// The live "Ray tracing: view" selector (docs/ray-tracing.md): the Graphics tab's row and its key step, while the game runs,
// through one picture at a time (Off, AO, Sun shadows, Lamps, GI, Reflections, and the guide buffers': Normal, Roughness, Albedo, F0, Guide coverage), for a developer to check the parts apart. The
// state is the row's value (vk_menu.h opts.rt_view, never saved); the parts ask name() where they read their debug setting, and
// our pass (vk_rt_show.cpp) asks drawn(). Nothing of Vulkan here, so that tests/test_rt_views.py can build and run these rules
// without the game.
//
// A view is a part's picture that exists already (RX_VK_RT_DEBUG=gi, refl), or one of our own (vk_rt_show.cpp: AO, Sun shadows
// and Lamps, drawn over the scene's colour by a pass of its own: the mask part's debug picture is no picture of its own, it is
// written into the light mask the game lights the scene with). To add one add a line to kViews and its part to ViewPart; a part's
// own picture is asked for with name() in that part, one of ours with drawn().
#pragma once

#include <cstdlib>
#include <cstring>

namespace mkwvk::rt {

/// The parts that draw a debug picture, as the ones that ask name(): the mask pass (its own picture of AO and sun shadows, which
/// RX_VK_RT_DEBUG=ao|shadow shows), GI, the reflections. kViewPartShow: our pass (vk_rt_show.cpp), which asks drawn()
enum ViewPart : int { kViewPartNone = -1, kViewPartMask, kViewPartGI, kViewPartRefl, kViewPartShow };

/// The selector's views in stepping order (the last five are ours, not #727's: the guide buffers, vk_rt_guides.cpp, drawn by vk_rt_show.cpp)
enum RtView : int { kViewOff, kViewAO, kViewShadow, kViewLamps, kViewGI, kViewRefl, kViewNormal, kViewNormalDetail, kViewRoughness, kViewAlbedo, kViewF0, kViewCoverage, kViewCount };

/// The bit view_parts adds to the parts' bits when the game's lamp list is read (above the RX_VK_RT bits, 1 to 16)
constexpr int kViewListed = 32;
/// (ours, not #727's) and the bit it adds when the guide buffers are on (RX_VK_RT_GUIDES, or the lantern lights' deferred way)
constexpr int kViewGuideBuffers = 64;
inline bool is_guide_view(int view) { return view >= kViewNormal && view <= kViewCoverage; }

/// bit: what must be on in the parts the selector is given (view_parts): the part's RX_VK_RT bit (vk_rt.h mode()), or for Lamps
/// kViewListed, the game's lamp list being read (vk_rt.h lights_on(), RX_VK_RT_LIGHTS=1). debug: the name RX_VK_RT_DEBUG gives
/// the picture of the part that has one. part: who draws the picture the selector shows. env_part: who draws the one
/// RX_VK_RT_DEBUG names, which stands until the row is moved (the mask part for ao and shadow, as it always did)
struct ViewInfo {
    const char* label;
    const char* debug;
    int bit;
    int part;
    int env_part;
};

inline const ViewInfo& view_info(int view) {
    static const ViewInfo kViews[kViewCount] = {
        {"Off", "", 0, kViewPartNone, kViewPartNone},
        {"AO", "ao", 1, kViewPartShow, kViewPartMask},
        {"Sun shadows", "shadow", 2, kViewPartShow, kViewPartMask},
        {"Lamps", "", kViewListed, kViewPartShow, kViewPartNone},
        {"GI", "gi", 4, kViewPartGI, kViewPartGI},
        {"Reflections", "refl", 8, kViewPartRefl, kViewPartRefl},
        {"Normal", "", kViewGuideBuffers, kViewPartShow, kViewPartNone},
        {"Normal-map detail", "", kViewGuideBuffers, kViewPartShow, kViewPartNone},
        {"Roughness", "", kViewGuideBuffers, kViewPartShow, kViewPartNone},
        {"Albedo", "", kViewGuideBuffers, kViewPartShow, kViewPartNone},
        {"F0", "", kViewGuideBuffers, kViewPartShow, kViewPartNone},
        {"Guide coverage", "", kViewGuideBuffers, kViewPartShow, kViewPartNone},
    };
    return kViews[view >= 0 && view < kViewCount ? view : 0];
}

/// The parts the selector is given: rt::mode() (the bits of RX_VK_RT), and kViewListed when the game's lamp list is read, kViewGuideBuffers when the guide buffers are on
inline int view_parts(int mode, bool lamp_list, bool guides = false) { return mode | (lamp_list ? kViewListed : 0) | (guides ? kViewGuideBuffers : 0); }

/// Whether a view can be shown: Off always; the others when their part is on (parts: view_parts) and,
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

/// The view RX_VK_RT_VIEW names at the start, for a test or a developer (the row is moved to it once, as the key would): a
/// view's debug name (ao, shadow, gi, refl), or sun, or lamps, or (ours) normal, normaldetail, roughness, albedo, f0, guides. Anything else is Off
inline int view_from_switch(const char* name) {
    if (!name || !*name) return kViewOff;
    if (!std::strcmp(name, "sun")) return kViewShadow;
    if (!std::strcmp(name, "lamps")) return kViewLamps;
    if (!std::strcmp(name, "normal")) return kViewNormal;
    if (!std::strcmp(name, "normaldetail")) return kViewNormalDetail;
    if (!std::strcmp(name, "roughness")) return kViewRoughness;
    if (!std::strcmp(name, "albedo")) return kViewAlbedo;
    if (!std::strcmp(name, "f0")) return kViewF0;
    if (!std::strcmp(name, "guides") || !std::strcmp(name, "coverage")) return kViewCoverage;
    return view_from_debug(name);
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

/// The selector's state, one frame at a time (tick, at the present) and as the parts ask it (name, drawn)
struct ViewSelector {
    struct Result {
        int view = kViewOff;      // the row's value to keep
        bool changed = false;     // the view shown is not the one before: log it
        bool skipped_refl = false;  // true once: the reflections are on and their views are not linked, so the key skips them
        bool skipped_lamps = false;  // true once: a part is on and the lamp list is not read, so the key skips the Lamps
    };

    /// Once a frame. row: the row's value; parts: view_parts(rt::mode(), the lamp list read); shown: the Ray tracing: show row;
    /// env: RX_VK_RT_DEBUG. The first call starts from env when it names one of the views that can be shown
    Result tick(int row, int parts, bool refl_linked, bool shown, const char* env) {
        Result r;
        bool from_env = false;
        if (!seeded_) {
            seeded_ = true;
            const int named = view_from_debug(env);
            if (named != kViewOff && view_available(named, parts, refl_linked)) row = named, from_env = true;
        }
        r.view = settle_view(row, seen_, parts, refl_linked);
        r.changed = r.view != seen_;
        if (r.changed) touched_ = true;
        seen_ = r.view;
        shown_ = shown;
        if (from_env) from_env_ = r.view;   // (the environment's own picture stands, drawn by the part that always drew it)
        else if (r.view != from_env_) from_env_ = kViewOff;   // (until the row is moved)
        if (!told_refl_ && (parts & view_info(kViewRefl).bit) != 0 && !refl_linked) told_refl_ = r.skipped_refl = true;
        if (!told_lamps_ && parts != 0 && (parts & kViewListed) == 0) told_lamps_ = r.skipped_lamps = true;
        return r;
    }

    /// The debug picture a part shows: nullptr while the selector was never used (the part keeps what the environment or its
    /// control file says), else its own picture's name when the view is its, "" (none) when it is another's or Off, and "" for
    /// every part while the Ray tracing: show row says the game's own picture. While RX_VK_RT_DEBUG's own picture stands (the
    /// row not moved since the start) it is the part's that always drew it, even for the views our pass draws
    const char* name(int part) const {
        if (!touched_) return nullptr;
        if (!shown_) return "";
        const ViewInfo& v = view_info(seen_);
        return (from_env_ != kViewOff ? v.env_part : v.part) == part ? v.debug : "";
    }

    /// The view our pass (vk_rt_show.cpp) draws this frame: AO, Sun shadows or Lamps; Off for none: the selector never used, the
    /// game's own picture shown, another part's view, or RX_VK_RT_DEBUG's own picture standing
    int drawn() const {
        if (!touched_ || !shown_ || from_env_ != kViewOff) return kViewOff;
        return view_info(seen_).part == kViewPartShow ? seen_ : kViewOff;
    }

    int seen() const { return seen_; }

private:
    int seen_ = kViewOff, from_env_ = kViewOff;
    bool seeded_ = false, touched_ = false, shown_ = true, told_refl_ = false, told_lamps_ = false;
};

inline ViewSelector& view_selector() {
    static ViewSelector s;
    return s;
}

/// The view to show at a part's read of its debug setting: its own picture's name, "" for none, nullptr to leave it alone
inline const char* view_name(int part) { return view_selector().name(part); }

/// The view our pass draws this frame (kViewOff: none): one load, for the draw hook
inline int view_drawn() { return view_selector().drawn(); }

/// Once a frame at the present (vk_menu.cpp): the row settled, the change logged
void views_present();

}  // namespace mkwvk::rt
