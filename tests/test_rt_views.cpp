// The Ray tracing: view selector's rules (gpu/vk/rt_views.h), run on invented values. tests/test_rt_views.py builds and runs this.
// No Vulkan, no game.
#include "../gpu/vk/rt_views.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rt = mkwvk::rt;

int main() {
    const int all = 15, linked = 1, unlinked = 0;

    // the table: the order the key steps in, the parts' bits and debug names
    CHECK("five views", rt::kViewCount == 5);
    CHECK("labels", !std::strcmp(rt::view_info(rt::kViewOff).label, "Off") && !std::strcmp(rt::view_info(rt::kViewAO).label, "AO") &&
                    !std::strcmp(rt::view_info(rt::kViewShadow).label, "Sun shadows") && !std::strcmp(rt::view_info(rt::kViewGI).label, "GI") &&
                    !std::strcmp(rt::view_info(rt::kViewRefl).label, "Reflections"));
    CHECK("debug names", !std::strcmp(rt::view_info(rt::kViewAO).debug, "ao") && !std::strcmp(rt::view_info(rt::kViewShadow).debug, "shadow") &&
                         !std::strcmp(rt::view_info(rt::kViewGI).debug, "gi") && !std::strcmp(rt::view_info(rt::kViewRefl).debug, "refl"));
    CHECK("bits", rt::view_info(rt::kViewAO).bit == 1 && rt::view_info(rt::kViewShadow).bit == 2 && rt::view_info(rt::kViewGI).bit == 4 &&
                  rt::view_info(rt::kViewRefl).bit == 8);
    CHECK("out of range is Off", !std::strcmp(rt::view_info(-1).label, "Off") && !std::strcmp(rt::view_info(99).label, "Off"));

    // availability: the part on; the reflections also need their build
    CHECK("Off is always there", rt::view_available(rt::kViewOff, 0, unlinked));
    CHECK("AO needs its bit", rt::view_available(rt::kViewAO, 1, unlinked) && !rt::view_available(rt::kViewAO, 14, linked));
    CHECK("shadows need theirs", rt::view_available(rt::kViewShadow, 2, unlinked) && !rt::view_available(rt::kViewShadow, 13, linked));
    CHECK("GI needs its bit", rt::view_available(rt::kViewGI, 4, unlinked) && !rt::view_available(rt::kViewGI, 11, linked));
    CHECK("reflections need their bit and the build", rt::view_available(rt::kViewRefl, 8, linked) && !rt::view_available(rt::kViewRefl, 8, unlinked) &&
                                                      !rt::view_available(rt::kViewRefl, 7, linked));
    CHECK("the lamps' bit is no view", !rt::view_available(rt::kViewAO, 16, linked));
    CHECK("not a view", !rt::view_available(-1, all, linked) && !rt::view_available(rt::kViewCount, all, linked));

    // the key: the next that can be shown, round to Off
    int v = rt::kViewOff;
    const int order[] = {rt::kViewAO, rt::kViewShadow, rt::kViewGI, rt::kViewRefl, rt::kViewOff, rt::kViewAO};
    for (int want : order) {
        v = rt::next_view(v, all, linked);
        CHECK("all on, linked: the order", v == want);
    }
    v = rt::kViewOff;
    for (int want : {rt::kViewAO, rt::kViewShadow, rt::kViewGI, rt::kViewOff}) {
        v = rt::next_view(v, all, unlinked);
        CHECK("reflections skipped when not linked", v == want);
    }
    CHECK("a part off is skipped", rt::next_view(rt::kViewAO, 1 | 4, linked) == rt::kViewGI);
    CHECK("only reflections on", rt::next_view(rt::kViewOff, 8, linked) == rt::kViewRefl && rt::next_view(rt::kViewRefl, 8, linked) == rt::kViewOff);
    CHECK("only reflections on, not linked: nothing to show", rt::next_view(rt::kViewOff, 8, unlinked) == rt::kViewOff);
    CHECK("no part on: the key changes nothing", rt::next_view(rt::kViewOff, 0, linked) == rt::kViewOff && rt::next_view(rt::kViewGI, 0, linked) == rt::kViewOff);
    CHECK("a bad value starts from Off", rt::next_view(77, all, linked) == rt::kViewAO && rt::next_view(-3, all, linked) == rt::kViewAO);

    // the menu's row moves one step at a time: a value that cannot be shown goes on in the direction it moved
    CHECK("up over a part that is off", rt::settle_view(rt::kViewShadow, rt::kViewAO, 1 | 4, linked) == rt::kViewGI);
    CHECK("down over a part that is off", rt::settle_view(rt::kViewShadow, rt::kViewGI, 1 | 4, linked) == rt::kViewAO);
    CHECK("up from the last to Off", rt::settle_view(rt::kViewRefl, rt::kViewGI, all, unlinked) == rt::kViewOff);
    CHECK("down from the reflections that cannot be shown", rt::settle_view(rt::kViewRefl, rt::kViewOff, all, unlinked) == rt::kViewOff);
    CHECK("down onto the reflections that cannot be shown", rt::settle_view(rt::kViewRefl, rt::kViewCount, all, unlinked) == rt::kViewGI);
    CHECK("a view that can be shown stays", rt::settle_view(rt::kViewGI, rt::kViewAO, all, linked) == rt::kViewGI);
    CHECK("the same value that cannot be shown goes up", rt::settle_view(rt::kViewGI, rt::kViewGI, 1, linked) == rt::kViewOff);
    CHECK("no part on: Off", rt::settle_view(rt::kViewRefl, rt::kViewOff, 0, linked) == rt::kViewOff);

    // RX_VK_RT_DEBUG naming a view
    CHECK("from the environment", rt::view_from_debug("ao") == rt::kViewAO && rt::view_from_debug("shadow") == rt::kViewShadow &&
                                  rt::view_from_debug("gi") == rt::kViewGI && rt::view_from_debug("refl") == rt::kViewRefl);
    CHECK("other pictures are no view", rt::view_from_debug("worldpos") == rt::kViewOff && rt::view_from_debug("gi_raw") == rt::kViewOff &&
                                        rt::view_from_debug("reflr") == rt::kViewOff && rt::view_from_debug("tlas") == rt::kViewOff);
    CHECK("unset, empty", rt::view_from_debug(nullptr) == rt::kViewOff && rt::view_from_debug("") == rt::kViewOff);

    // RX_VK_RT_VIEWS
    CHECK("switch values", !rt::switch_is_on(nullptr) && !rt::switch_is_on("") && !rt::switch_is_on("0") && !rt::switch_is_on("off") && rt::switch_is_on("1") &&
                           rt::switch_is_on("yes"));
    CHECK("linked by the switch", rt::refl_views_linked("1", nullptr) && !rt::refl_views_linked("0", "") && !rt::refl_views_linked(nullptr, nullptr));
    CHECK("linked by a reflection debug view as before", rt::refl_views_linked(nullptr, "refl") && rt::refl_views_linked(nullptr, "reflv") &&
                                                         !rt::refl_views_linked(nullptr, "gi") && !rt::refl_views_linked(nullptr, "tlas"));

    // the selector over frames
    {
        rt::ViewSelector s;
        CHECK("untouched: the parts keep their own", s.name(rt::kViewPartMask) == nullptr && s.name(rt::kViewPartGI) == nullptr && s.name(rt::kViewPartRefl) == nullptr);
        rt::ViewSelector::Result r = s.tick(0, all, linked, true, "worldpos");
        CHECK("an environment view that is none of ours is left alone", r.view == rt::kViewOff && !r.changed && s.name(rt::kViewPartMask) == nullptr);
        r = s.tick(0, all, linked, true, "worldpos");
        CHECK("still untouched", !r.changed && s.name(rt::kViewPartGI) == nullptr);
        r = s.tick(rt::kViewGI, all, linked, true, "worldpos");
        CHECK("the row set: shown, changed", r.view == rt::kViewGI && r.changed);
        CHECK("GI's part gets its picture, the others none", !std::strcmp(s.name(rt::kViewPartGI), "gi") && !std::strcmp(s.name(rt::kViewPartMask), "") &&
                                                             !std::strcmp(s.name(rt::kViewPartRefl), ""));
        r = s.tick(rt::kViewGI, all, linked, true, "worldpos");
        CHECK("no change, no log", !r.changed);
        r = s.tick(rt::kViewGI, all, linked, false, "");
        CHECK("the game's own picture shown: no view", !std::strcmp(s.name(rt::kViewPartGI), "") && !r.changed && r.view == rt::kViewGI);
        r = s.tick(rt::kViewGI, all, linked, true, "");
        CHECK("and back", !std::strcmp(s.name(rt::kViewPartGI), "gi"));
        r = s.tick(rt::kViewOff, all, linked, true, "");
        CHECK("Off after use: every part says none, not nullptr", r.changed && !std::strcmp(s.name(rt::kViewPartGI), "") && !std::strcmp(s.name(rt::kViewPartMask), ""));
        r = s.tick(rt::kViewShadow, all, linked, true, "");
        CHECK("shadows are the mask part's", !std::strcmp(s.name(rt::kViewPartMask), "shadow"));
        r = s.tick(rt::kViewAO, all, linked, true, "");
        CHECK("AO is the mask part's", !std::strcmp(s.name(rt::kViewPartMask), "ao"));
        r = s.tick(rt::kViewRefl, all, linked, true, "");
        CHECK("reflections", !std::strcmp(s.name(rt::kViewPartRefl), "refl") && !std::strcmp(s.name(rt::kViewPartMask), ""));
    }
    {
        rt::ViewSelector s;   // started with RX_VK_RT_DEBUG=ao
        rt::ViewSelector::Result r = s.tick(0, all, linked, true, "ao");
        CHECK("the start takes the environment's view", r.view == rt::kViewAO && r.changed && !std::strcmp(s.name(rt::kViewPartMask), "ao"));
        r = s.tick(r.view, all, linked, true, "ao");
        CHECK("and keeps it", r.view == rt::kViewAO && !r.changed);
        r = s.tick(rt::next_view(r.view, all, linked), all, linked, true, "ao");
        CHECK("the key steps on from it", r.view == rt::kViewShadow && r.changed);
    }
    {
        rt::ViewSelector s;   // RX_VK_RT_DEBUG=ao with the AO part off: not a view
        rt::ViewSelector::Result r = s.tick(0, 2, linked, true, "ao");
        CHECK("an environment view whose part is off is not taken", r.view == rt::kViewOff && !r.changed && s.name(rt::kViewPartMask) == nullptr);
    }
    {
        rt::ViewSelector s;   // the reflections on, their views not linked: told once
        rt::ViewSelector::Result r = s.tick(0, all, unlinked, true, "");
        CHECK("told once", r.skipped_refl);
        r = s.tick(0, all, unlinked, true, "");
        CHECK("not again", !r.skipped_refl);
        rt::ViewSelector t;
        CHECK("linked: nothing to tell", !t.tick(0, all, linked, true, "").skipped_refl);
        rt::ViewSelector u;
        CHECK("reflections off: nothing to tell", !u.tick(0, 7, unlinked, true, "").skipped_refl);
        r = s.tick(rt::kViewRefl, all, unlinked, true, "");
        CHECK("a row set to the reflections that cannot be shown moves on", r.view == rt::kViewOff && r.changed == false);
    }
    std::puts("ok");
    return 0;
}
