// The Ray tracing: view selector's rules (gpu/vk/rt_views.h) and its own pictures' rules (gpu/vk/rt_show_policy.h), run on invented values.
// tests/test_rt_views.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_show_policy.h"
#include "../gpu/vk/rt_views.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rt = mkwvk::rt;
namespace show = mkwvk::rt_show;

int main() {
    const int all = 15, linked = 1, unlinked = 0;
    const int listed = rt::kViewListed;
    const int every = all | listed;   // (every part on and the game's lamp list read)

    // the table: the order the key steps in, the parts' bits and debug names
    CHECK("twelve views: the six, and ours: Normal, Normal-map detail, Roughness, Albedo, F0, Guide coverage", rt::kViewCount == 12 && rt::kViewNormal == rt::kViewRefl + 1 && rt::kViewNormalDetail == rt::kViewNormal + 1 &&
                                                                                                           rt::kViewCoverage == rt::kViewCount - 1);
    CHECK("labels", !std::strcmp(rt::view_info(rt::kViewOff).label, "Off") && !std::strcmp(rt::view_info(rt::kViewAO).label, "AO") &&
                    !std::strcmp(rt::view_info(rt::kViewShadow).label, "Sun shadows") && !std::strcmp(rt::view_info(rt::kViewLamps).label, "Lamps") &&
                    !std::strcmp(rt::view_info(rt::kViewGI).label, "GI") && !std::strcmp(rt::view_info(rt::kViewRefl).label, "Reflections"));
    CHECK("Lamps follow Sun shadows", rt::kViewLamps == rt::kViewShadow + 1 && rt::kViewGI == rt::kViewLamps + 1);
    CHECK("debug names", !std::strcmp(rt::view_info(rt::kViewAO).debug, "ao") && !std::strcmp(rt::view_info(rt::kViewShadow).debug, "shadow") &&
                         !std::strcmp(rt::view_info(rt::kViewLamps).debug, "") && !std::strcmp(rt::view_info(rt::kViewGI).debug, "gi") &&
                         !std::strcmp(rt::view_info(rt::kViewRefl).debug, "refl"));
    CHECK("bits", rt::view_info(rt::kViewAO).bit == 1 && rt::view_info(rt::kViewShadow).bit == 2 && rt::view_info(rt::kViewGI).bit == 4 &&
                  rt::view_info(rt::kViewRefl).bit == 8 && rt::view_info(rt::kViewLamps).bit == rt::kViewListed);
    CHECK("the list's bit is above every RX_VK_RT bit", rt::kViewListed > 16 && rt::kViewListed == 32);
    CHECK("who draws what", rt::view_info(rt::kViewAO).part == rt::kViewPartShow && rt::view_info(rt::kViewShadow).part == rt::kViewPartShow &&
                            rt::view_info(rt::kViewLamps).part == rt::kViewPartShow && rt::view_info(rt::kViewGI).part == rt::kViewPartGI &&
                            rt::view_info(rt::kViewRefl).part == rt::kViewPartRefl);
    CHECK("the environment's pictures are the parts' own", rt::view_info(rt::kViewAO).env_part == rt::kViewPartMask &&
                                                           rt::view_info(rt::kViewShadow).env_part == rt::kViewPartMask &&
                                                           rt::view_info(rt::kViewLamps).env_part == rt::kViewPartNone &&
                                                           rt::view_info(rt::kViewGI).env_part == rt::kViewPartGI && rt::view_info(rt::kViewRefl).env_part == rt::kViewPartRefl);
    CHECK("out of range is Off", !std::strcmp(rt::view_info(-1).label, "Off") && !std::strcmp(rt::view_info(99).label, "Off"));
    CHECK("the parts the selector is given", rt::view_parts(15, false) == 15 && rt::view_parts(15, true) == (15 | listed) && rt::view_parts(0, true) == listed);
    // the guide buffers' views (ours): they need the guides on, drawn by our pass, no RX_VK_RT_DEBUG name
    const int guides = rt::kViewGuideBuffers;
    CHECK("the guides' bit is above the list's and every RX_VK_RT bit", guides == 64 && guides > listed && rt::view_parts(0, false, true) == guides && rt::view_parts(15, true, true) == (15 | listed | guides) &&
                                                                         rt::view_parts(15, false, false) == 15);
    CHECK("labels of the guide views", !std::strcmp(rt::view_info(rt::kViewNormal).label, "Normal") && !std::strcmp(rt::view_info(rt::kViewNormalDetail).label, "Normal-map detail") &&
                                       !std::strcmp(rt::view_info(rt::kViewRoughness).label, "Roughness") &&
                                       !std::strcmp(rt::view_info(rt::kViewAlbedo).label, "Albedo") && !std::strcmp(rt::view_info(rt::kViewF0).label, "F0") &&
                                       !std::strcmp(rt::view_info(rt::kViewCoverage).label, "Guide coverage"));
    for (int g = rt::kViewNormal; g <= rt::kViewCoverage; g++) {
        CHECK("a guide view: drawn by our pass, bit 64, no debug name (RX_VK_RT_DEBUG=normal is the scene part's own picture)", rt::is_guide_view(g) && rt::view_info(g).part == rt::kViewPartShow &&
                                                                                                                                  rt::view_info(g).bit == guides && !*rt::view_info(g).debug &&
                                                                                                                                  rt::view_info(g).env_part == rt::kViewPartNone);
        CHECK("a guide view needs the guides", rt::view_available(g, guides, unlinked) && !rt::view_available(g, every, linked) && !rt::view_available(g, 0, linked));
    }
    CHECK("the others are no guide views", !rt::is_guide_view(rt::kViewOff) && !rt::is_guide_view(rt::kViewRefl) && !rt::is_guide_view(rt::kViewCount) && !rt::is_guide_view(-1));
    {
        int at = rt::kViewOff;
        for (int want : {rt::kViewNormal, rt::kViewNormalDetail, rt::kViewRoughness, rt::kViewAlbedo, rt::kViewF0, rt::kViewCoverage, rt::kViewOff, rt::kViewNormal}) {
            at = rt::next_view(at, guides, unlinked);
            CHECK("the guides alone: the key steps through the six and back to Off", at == want);
        }
        at = rt::kViewOff;
        for (int want : {rt::kViewAO, rt::kViewShadow, rt::kViewLamps, rt::kViewGI, rt::kViewRefl, rt::kViewNormal, rt::kViewNormalDetail, rt::kViewRoughness, rt::kViewAlbedo, rt::kViewF0, rt::kViewCoverage, rt::kViewOff}) {
            at = rt::next_view(at, every | guides, linked);
            CHECK("everything on: the guides follow the reflections", at == want);
        }
    }
    CHECK("RX_VK_RT_VIEW names them", rt::view_from_switch("normal") == rt::kViewNormal && rt::view_from_switch("normaldetail") == rt::kViewNormalDetail && rt::view_from_switch("roughness") == rt::kViewRoughness && rt::view_from_switch("albedo") == rt::kViewAlbedo &&
                                      rt::view_from_switch("f0") == rt::kViewF0 && rt::view_from_switch("guides") == rt::kViewCoverage && rt::view_from_switch("coverage") == rt::kViewCoverage);
    CHECK("RX_VK_RT_DEBUG does not", rt::view_from_debug("normal") == rt::kViewOff && rt::view_from_debug("f0") == rt::kViewOff && rt::view_from_debug("guides") == rt::kViewOff);
    {
        rt::ViewSelector s;
        const rt::ViewSelector::Result r = s.tick(rt::kViewAlbedo, every | guides, linked, true, "");
        CHECK("the selector over a guide view: ours draws it, no part has a picture", r.view == rt::kViewAlbedo && s.drawn() == rt::kViewAlbedo && !std::strcmp(s.name(rt::kViewPartMask), "") &&
                                                                                    !std::strcmp(s.name(rt::kViewPartGI), "") && !std::strcmp(s.name(rt::kViewPartRefl), ""));
        rt::ViewSelector t;
        const rt::ViewSelector::Result q = t.tick(rt::kViewAlbedo, every, linked, true, "");
        CHECK("the guides off: the row moves on", q.view != rt::kViewAlbedo && t.drawn() == rt::kViewOff);
    }

    // availability: the part on; the reflections also need their build; the lamps the game's list
    CHECK("Off is always there", rt::view_available(rt::kViewOff, 0, unlinked));
    CHECK("AO needs its bit", rt::view_available(rt::kViewAO, 1, unlinked) && !rt::view_available(rt::kViewAO, 14, linked));
    CHECK("shadows need theirs", rt::view_available(rt::kViewShadow, 2, unlinked) && !rt::view_available(rt::kViewShadow, 13, linked));
    CHECK("GI needs its bit", rt::view_available(rt::kViewGI, 4, unlinked) && !rt::view_available(rt::kViewGI, 11, linked));
    CHECK("reflections need their bit and the build", rt::view_available(rt::kViewRefl, 8, linked) && !rt::view_available(rt::kViewRefl, 8, unlinked) &&
                                                      !rt::view_available(rt::kViewRefl, 7, linked));
    CHECK("the lamps need the list, and no RX_VK_RT bit of their own", rt::view_available(rt::kViewLamps, listed, unlinked) && rt::view_available(rt::kViewLamps, 1 | listed, linked) &&
                                                                        !rt::view_available(rt::kViewLamps, all, linked) && !rt::view_available(rt::kViewLamps, 16, linked));
    CHECK("the lamp shadows' bit is no view", !rt::view_available(rt::kViewAO, 16, linked));
    CHECK("not a view", !rt::view_available(-1, every, linked) && !rt::view_available(rt::kViewCount, every, linked));

    // the key: the next that can be shown, round to Off
    int v = rt::kViewOff;
    const int order[] = {rt::kViewAO, rt::kViewShadow, rt::kViewLamps, rt::kViewGI, rt::kViewRefl, rt::kViewOff, rt::kViewAO};
    for (int want : order) {
        v = rt::next_view(v, every, linked);
        CHECK("all on, listed, linked: the order", v == want);
    }
    v = rt::kViewOff;
    for (int want : {rt::kViewAO, rt::kViewShadow, rt::kViewGI, rt::kViewRefl, rt::kViewOff}) {
        v = rt::next_view(v, all, linked);
        CHECK("the lamps skipped when the list is not read", v == want);
    }
    v = rt::kViewOff;
    for (int want : {rt::kViewAO, rt::kViewShadow, rt::kViewLamps, rt::kViewGI, rt::kViewOff}) {
        v = rt::next_view(v, every, unlinked);
        CHECK("reflections skipped when not linked", v == want);
    }
    CHECK("a part off is skipped", rt::next_view(rt::kViewAO, 1 | 4, linked) == rt::kViewGI);
    CHECK("the lamps alone with a part on", rt::next_view(rt::kViewOff, 16 | listed, linked) == rt::kViewLamps && rt::next_view(rt::kViewLamps, 16 | listed, linked) == rt::kViewOff);
    CHECK("only reflections on", rt::next_view(rt::kViewOff, 8, linked) == rt::kViewRefl && rt::next_view(rt::kViewRefl, 8, linked) == rt::kViewOff);
    CHECK("only reflections on, not linked: nothing to show", rt::next_view(rt::kViewOff, 8, unlinked) == rt::kViewOff);
    CHECK("no part on: the key changes nothing", rt::next_view(rt::kViewOff, 0, linked) == rt::kViewOff && rt::next_view(rt::kViewGI, 0, linked) == rt::kViewOff);
    CHECK("a bad value starts from Off", rt::next_view(77, every, linked) == rt::kViewAO && rt::next_view(-3, every, linked) == rt::kViewAO);

    // the menu's row moves one step at a time: a value that cannot be shown goes on in the direction it moved
    CHECK("up over a part that is off", rt::settle_view(rt::kViewShadow, rt::kViewAO, 1 | 4, linked) == rt::kViewGI);
    CHECK("down over a part that is off", rt::settle_view(rt::kViewShadow, rt::kViewGI, 1 | 4, linked) == rt::kViewAO);
    CHECK("up over the lamps that are not listed", rt::settle_view(rt::kViewLamps, rt::kViewShadow, all, linked) == rt::kViewGI);
    CHECK("down over the lamps that are not listed", rt::settle_view(rt::kViewLamps, rt::kViewGI, all, linked) == rt::kViewShadow);
    CHECK("the lamps stay when listed", rt::settle_view(rt::kViewLamps, rt::kViewShadow, every, linked) == rt::kViewLamps);
    CHECK("up from the last to Off", rt::settle_view(rt::kViewRefl, rt::kViewGI, every, unlinked) == rt::kViewOff);
    CHECK("down from the reflections that cannot be shown", rt::settle_view(rt::kViewRefl, rt::kViewOff, every, unlinked) == rt::kViewOff);
    CHECK("down onto the reflections that cannot be shown", rt::settle_view(rt::kViewRefl, rt::kViewCount, every, unlinked) == rt::kViewGI);
    CHECK("a view that can be shown stays", rt::settle_view(rt::kViewGI, rt::kViewAO, every, linked) == rt::kViewGI);
    CHECK("the same value that cannot be shown goes up", rt::settle_view(rt::kViewGI, rt::kViewGI, 1, linked) == rt::kViewOff);
    CHECK("no part on: Off", rt::settle_view(rt::kViewRefl, rt::kViewOff, 0, linked) == rt::kViewOff);

    // RX_VK_RT_DEBUG naming a view
    CHECK("from the environment", rt::view_from_debug("ao") == rt::kViewAO && rt::view_from_debug("shadow") == rt::kViewShadow &&
                                  rt::view_from_debug("gi") == rt::kViewGI && rt::view_from_debug("refl") == rt::kViewRefl);
    CHECK("other pictures are no view", rt::view_from_debug("worldpos") == rt::kViewOff && rt::view_from_debug("gi_raw") == rt::kViewOff &&
                                        rt::view_from_debug("reflr") == rt::kViewOff && rt::view_from_debug("tlas") == rt::kViewOff &&
                                        rt::view_from_debug("lamps") == rt::kViewOff);
    CHECK("unset, empty", rt::view_from_debug(nullptr) == rt::kViewOff && rt::view_from_debug("") == rt::kViewOff);
    // RX_VK_RT_VIEW: the row's start, by the views' short names
    CHECK("the start's view", rt::view_from_switch("ao") == rt::kViewAO && rt::view_from_switch("sun") == rt::kViewShadow &&
                                  rt::view_from_switch("shadow") == rt::kViewShadow && rt::view_from_switch("lamps") == rt::kViewLamps &&
                                  rt::view_from_switch("gi") == rt::kViewGI && rt::view_from_switch("refl") == rt::kViewRefl);
    CHECK("no start's view", rt::view_from_switch(nullptr) == rt::kViewOff && rt::view_from_switch("") == rt::kViewOff &&
                                 rt::view_from_switch("tlas") == rt::kViewOff && rt::view_from_switch("Lamps") == rt::kViewOff);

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
        CHECK("untouched: our pass draws nothing", s.drawn() == rt::kViewOff);
        rt::ViewSelector::Result r = s.tick(0, every, linked, true, "worldpos");
        CHECK("an environment view that is none of ours is left alone", r.view == rt::kViewOff && !r.changed && s.name(rt::kViewPartMask) == nullptr);
        r = s.tick(0, every, linked, true, "worldpos");
        CHECK("still untouched", !r.changed && s.name(rt::kViewPartGI) == nullptr && s.drawn() == rt::kViewOff);
        r = s.tick(rt::kViewGI, every, linked, true, "worldpos");
        CHECK("the row set: shown, changed", r.view == rt::kViewGI && r.changed);
        CHECK("GI's part gets its picture, the others none", !std::strcmp(s.name(rt::kViewPartGI), "gi") && !std::strcmp(s.name(rt::kViewPartMask), "") &&
                                                             !std::strcmp(s.name(rt::kViewPartRefl), ""));
        CHECK("GI is not ours", s.drawn() == rt::kViewOff);
        r = s.tick(rt::kViewGI, every, linked, true, "worldpos");
        CHECK("no change, no log", !r.changed);
        r = s.tick(rt::kViewGI, every, linked, false, "");
        CHECK("the game's own picture shown: no view", !std::strcmp(s.name(rt::kViewPartGI), "") && !r.changed && r.view == rt::kViewGI);
        r = s.tick(rt::kViewGI, every, linked, true, "");
        CHECK("and back", !std::strcmp(s.name(rt::kViewPartGI), "gi"));
        r = s.tick(rt::kViewOff, every, linked, true, "");
        CHECK("Off after use: every part says none, not nullptr", r.changed && !std::strcmp(s.name(rt::kViewPartGI), "") && !std::strcmp(s.name(rt::kViewPartMask), "") &&
                                                                   s.drawn() == rt::kViewOff);
        r = s.tick(rt::kViewShadow, every, linked, true, "");
        CHECK("shadows are ours: the mask part's own picture stays off", s.drawn() == rt::kViewShadow && !std::strcmp(s.name(rt::kViewPartMask), "") &&
                                                                          !std::strcmp(s.name(rt::kViewPartGI), ""));
        r = s.tick(rt::kViewAO, every, linked, true, "");
        CHECK("AO is ours", s.drawn() == rt::kViewAO && !std::strcmp(s.name(rt::kViewPartMask), ""));
        r = s.tick(rt::kViewLamps, every, linked, true, "");
        CHECK("lamps are ours, no part has a picture", s.drawn() == rt::kViewLamps && !std::strcmp(s.name(rt::kViewPartMask), "") &&
                                                       !std::strcmp(s.name(rt::kViewPartGI), "") && !std::strcmp(s.name(rt::kViewPartRefl), ""));
        r = s.tick(rt::kViewLamps, every, linked, false, "");
        CHECK("the game's own picture shown: ours draws nothing", s.drawn() == rt::kViewOff && !r.changed);
        r = s.tick(rt::kViewLamps, every, linked, true, "");
        CHECK("and back to ours", s.drawn() == rt::kViewLamps);
        r = s.tick(rt::kViewRefl, every, linked, true, "");
        CHECK("reflections", !std::strcmp(s.name(rt::kViewPartRefl), "refl") && !std::strcmp(s.name(rt::kViewPartMask), "") && s.drawn() == rt::kViewOff);
    }
    {
        rt::ViewSelector s;   // started with RX_VK_RT_DEBUG=ao: the mask part's own picture stands, as it always did, ours draws nothing
        rt::ViewSelector::Result r = s.tick(0, every, linked, true, "ao");
        CHECK("the start takes the environment's view", r.view == rt::kViewAO && r.changed && !std::strcmp(s.name(rt::kViewPartMask), "ao"));
        CHECK("which the mask part draws, not ours", s.drawn() == rt::kViewOff && !std::strcmp(s.name(rt::kViewPartGI), ""));
        r = s.tick(r.view, every, linked, true, "ao");
        CHECK("and keeps it", r.view == rt::kViewAO && !r.changed && !std::strcmp(s.name(rt::kViewPartMask), "ao") && s.drawn() == rt::kViewOff);
        r = s.tick(rt::next_view(r.view, every, linked), every, linked, true, "ao");
        CHECK("the key steps on from it", r.view == rt::kViewShadow && r.changed);
        CHECK("the environment's picture gives way to ours", s.drawn() == rt::kViewShadow && !std::strcmp(s.name(rt::kViewPartMask), ""));
        r = s.tick(rt::kViewAO, every, linked, true, "ao");
        CHECK("back on AO the row's own picture is ours, not the environment's again", s.drawn() == rt::kViewAO && !std::strcmp(s.name(rt::kViewPartMask), ""));
    }
    {
        rt::ViewSelector s;   // RX_VK_RT_DEBUG=shadow, and the game's own picture shown
        rt::ViewSelector::Result r = s.tick(0, every, linked, false, "shadow");
        CHECK("the environment's shadow view, the game's own picture shown: nothing", r.view == rt::kViewShadow && !std::strcmp(s.name(rt::kViewPartMask), "") && s.drawn() == rt::kViewOff);
        r = s.tick(r.view, every, linked, true, "shadow");
        CHECK("shown again: the mask part's own picture", !std::strcmp(s.name(rt::kViewPartMask), "shadow") && s.drawn() == rt::kViewOff);
    }
    {
        rt::ViewSelector s;   // RX_VK_RT_DEBUG=gi: GI's own picture, as it was
        rt::ViewSelector::Result r = s.tick(0, every, linked, true, "gi");
        CHECK("the environment's GI view", r.view == rt::kViewGI && !std::strcmp(s.name(rt::kViewPartGI), "gi") && s.drawn() == rt::kViewOff);
    }
    {
        rt::ViewSelector s;   // RX_VK_RT_DEBUG=ao with the AO part off: not a view
        rt::ViewSelector::Result r = s.tick(0, 2, linked, true, "ao");
        CHECK("an environment view whose part is off is not taken", r.view == rt::kViewOff && !r.changed && s.name(rt::kViewPartMask) == nullptr);
    }
    {
        rt::ViewSelector s;   // the reflections on, their views not linked: told once
        rt::ViewSelector::Result r = s.tick(0, every, unlinked, true, "");
        CHECK("told once", r.skipped_refl);
        r = s.tick(0, every, unlinked, true, "");
        CHECK("not again", !r.skipped_refl);
        rt::ViewSelector t;
        CHECK("linked: nothing to tell", !t.tick(0, every, linked, true, "").skipped_refl);
        rt::ViewSelector u;
        CHECK("reflections off: nothing to tell", !u.tick(0, 7, unlinked, true, "").skipped_refl);
        r = s.tick(rt::kViewRefl, every, unlinked, true, "");
        CHECK("a row set to the reflections that cannot be shown moves on", r.view == rt::kViewOff && r.changed == false);
    }
    {
        rt::ViewSelector s;   // a part on and the game's lamp list not read: the lamps are skipped, told once
        rt::ViewSelector::Result r = s.tick(0, all, linked, true, "");
        CHECK("the lamps' skip told once", r.skipped_lamps);
        r = s.tick(0, all, linked, true, "");
        CHECK("not again", !r.skipped_lamps);
        r = s.tick(rt::kViewLamps, all, linked, true, "");
        CHECK("a row set to the lamps that cannot be shown moves on", r.view == rt::kViewGI && r.changed);
        rt::ViewSelector t;
        CHECK("the list read: nothing to tell", !t.tick(0, every, linked, true, "").skipped_lamps);
        rt::ViewSelector u;
        r = u.tick(rt::kViewLamps, every, linked, true, "");
        CHECK("the lamps shown when the list is read", r.view == rt::kViewLamps && u.drawn() == rt::kViewLamps);
        r = u.tick(rt::kViewLamps, all, linked, true, "");
        CHECK("the list gone (a part changed): the row moves on", r.view != rt::kViewLamps && u.drawn() == rt::kViewOff);
    }

    // the pictures' own rules (rt_show_policy.h)
    CHECK("AO is the mask's r", show::ao_term(0.25f) == 0.25f && show::ao_term(-1.0f) == 0.0f && show::ao_term(2.0f) == 1.0f);
    CHECK("the sun is g times b times a", show::sun_term(1.0f, 1.0f, 0.5f) == 0.5f && show::sun_term(0.5f, 0.5f, 1.0f) == 0.25f && show::sun_term(1.0f, 0.0f, 1.0f) == 0.0f &&
                                          show::sun_term(2.0f, 2.0f, 2.0f) == 1.0f);
    CHECK("the sky is open and lit", show::kSkyTerm == 1.0f);
    CHECK("the lamps shown are the ones the lamp shadows trace", show::lamp_shown(0, 0) && show::lamp_shown(1, 0) && show::lamp_shown(2, 0) && !show::lamp_shown(5, 0) &&
                                                                  !show::lamp_shown(3, 0) && !show::lamp_shown(101, 1) && !show::lamp_shown(104, 0));
    CHECK("the fairy only when she is shadowed too", !show::lamp_shown(100, 0) && show::lamp_shown(100, 1) && !show::lamp_shown(100, 2));
    CHECK("the lamps' scale undoes the 1 / pi", show::lamp_term(0.31830988618f, 1.0f) > 0.99999f && show::lamp_term(0.31830988618f, 1.0f) < 1.00001f &&
                                                 show::lamp_term(1.0f, 0.0f) == 0.0f);
    std::puts("ok");
    return 0;
}
