// Ray-traced global illumination (vk_rt.h, RX_VK_RT bit 4): one bounce of diffuse light, gathered each frame
// from the scene's depth and the frame before's lit colour, and added inside the game's own lighting programs.
//
// THE WAY IN (docs/ray-tracing.md has the research). OoT is a forward renderer with no G-buffer; its diffuse ambient is, per pixel,
//     ambient = baked SH probe of the object * the light mask's occlusion + a sky/ground hemisphere term
// times the albedo, in every lit program. The bounce light goes in at that sum: the fragment module's SPIR-V is given two
// texture lookups there (rt_gi_spirv.h) when the module is made from the program cache (gi_patch_fragment, called from
// vk_progcache.cpp):
//     ambient = max(ambient * scale + added, 0)
// so what the rays found is multiplied by the material's own albedo and by nothing else. The textures are in descriptor
// set 1 of those programs (gi_set_layout, gi_bind_set): this frame's results for draws into the scene, a white and a
// black texel for any other target. Nothing of the shader translator is touched, so its stamp and every kept program stay.
//
// THE FRAME. Before the first lit draw into the scene's colour (the depth pre-pass is complete by then), at half its size:
//   rt_gi_trace.comp     position and normal from the depth; RX_VK_RT_GI_RAYS cosine-weighted rays a pixel, each a ray query
//                        against rt::scene_tlas (when there is one) and a march against the depth buffer, the nearer hit
//                        counting; a hit's radiance is the frame before's lit colour there
//   rt_gi_temporal.comp  added to the history, found through the two cameras, rejected by depth and normal
//   rt_gi_atrous.comp    RX_VK_RT_GI_FILTER a-trous steps along each surface
//   (blits)              the filtered light and covered share over regions of the picture: the levels of an image
//   rt_gi_upsample.comp  to the scene's size, by each pixel's own plane: the scale, and the added light when asked for
// and before the fog's composite (1a7482c0ec9991ea; or when the game leaves the scene's target, where there is no fog):
//   rt_gi_capture.comp   the lit colour kept for the next frame's rays, with blurred levels for hits off the screen
//   rt_gi_apply.comp     only for RX_VK_RT_DEBUG's pictures and RX_VK_RT_GI_WAY=composite
//
// ENERGY (docs/ray-tracing.md has the measurements). The game's ambient is baked: one SH probe an object, holding the light that
// reaches the object from its surroundings, the bounce the bake saw and the lights it was baked with. Three ways of putting
// the rays' light (B: only from hits within RX_VK_RT_GI_LENGTH, nothing for the sky, which is the probe's) into it were
// built and measured:
//  - added whole (RX_VK_RT_GI_ADD=1, RX_VK_RT_GI_REPLACE=0): the probe holds that bounce already, so it is there twice:
//    +3 to +4 % of a whole picture's light outdoors, a third more ambient in a closed room;
//  - a share of the game's ambient replaced by the covered share of the hemisphere (RX_VK_RT_GI_OCCLUDE): Inside the Deku
//    Tree lost 32 % of its light, because its probes are baked with lights the rays cannot see;
//  - added less its own regional mean (RX_VK_RT_GI_ADD=1, RX_VK_RT_GI_REPLACE=0.75): right in energy (+-1 % in every
//    place) and next to invisible, the bounce being a few percent of what the probe holds.
// What the probe cannot hold is how that light is spread from pixel to pixel and what colour it has there, and that is
// what the rays know. So the ambient is SCALED by it as well. B / a is what the things round a pixel shine with (a: the
// covered share of its hemisphere), and L the same over the region of the picture round it; over its covered share the
// ambient takes their ratio, channel by channel:
//     scale = 1 + RX_VK_RT_GI_STRENGTH * (B / L - a)          (held between 1 and 2.5: rt_gi_upsample.comp)
// and, by default, the bounce itself is ADDED on top of that (RX_VK_RT_GI_ADD=2, RX_VK_RT_GI_REPLACE=0): plain to see,
// and the game's light only ever gains. Neither term can darken a pixel: the scale's floor is 1 (at 0.3 it took 4 to 18 %
// off shaded ground where what stands near is darker than round about), and the added term is never below 0. It counts
// twice what the baked probe holds of that bounce. Pre-fog scene colour off -> on: Kokiri's spawn +11 %, Kakariko's gate
// +5 %, the Deku Tree +17 to +30 %, Dodongo's Cavern +27 %. ADD=0 is the scale alone, which keeps the game's level within
// -1.5 to +2.5 % (the ratio sums to zero over a region); the area's row (area_set) sets ADD and the reach per kind of place.
//
// SWITCHES (read once; all need RX_VK_RT's bit 4):
//   RX_VK_RT_GI_RAYS=<1-16>       rays a half-size pixel a frame (1)
//   RX_VK_RT_GI_KERNEL=3|5        the filter's taps a step: 3 x 3 (default) or 5 x 5
//   RX_VK_RT_GI_LENGTH=<m>        how far a ray goes, world units = metres (8)
//   RX_VK_RT_GI_STRENGTH=<x>      how far the ambient follows the rays' distribution (1; 0: not at all)
//   RX_VK_RT_GI_REGION=<3-9>      the region the light is compared with: a level of the half-size picture (7: a texel about
//                                 1/15 of its width, blended)
//   RX_VK_RT_GI_ADD=<x>           the light itself added on top, times this (2; measured in Kokiri, linear, before the fog: at 1 the house front in shade +15 %, a trunk
//                                 +6 %, the sunlit path +3 %; at 3: +35 %, +18 %, +4 %, the whole picture +11 %. Chosen for bounce light that
//                                 is plain to see; it counts twice what the baked probe holds of it, +3 to 4 % of a picture's
//                                 light outdoors. 0: the scale alone, which keeps the game's level)
//   RX_VK_RT_GI_REPLACE=<0-1>     how much of its regional mean is taken off what is added (0)
//   RX_VK_RT_GI_OCCLUDE=<0-1>     the covered share of the hemisphere taken off the game's own ambient (0)
//   RX_VK_RT_GI_NEAR=<m>          hits nearer than this are not counted as covered (0; for OCCLUDE: the reach of the game's own
//                                 occlusion, about 1)
//   RX_VK_RT_GI_HISTORY=<frames>  the longest history (32; 1: none)
//   RX_VK_RT_GI_FILTER=<0-6>      a-trous steps (4; 0: none)
//   RX_VK_RT_GI_STEPS=<4-64>      depth-buffer march: steps a ray (16)
//   RX_VK_RT_GI_THICKNESS=<x>     depth-buffer march: how thick a surface is taken to be, as a share of its depth (0.05)
//   RX_VK_RT_GI_CLAMP=<x>         a hit's radiance is held under this, scene units (8): fireflies from lamps' cores
//   RX_VK_RT_GI_FALLBACK=<0-1>    the weight of the guess for hits the frame before did not show (0.5)
//   RX_VK_RT_GI_HOLD=<x>          the range the history is held to round this frame's rays, times its default (1; 0: not held)
//   RX_VK_RT_GI_FEEDBACK=1        the next frame gathers onto the first filter step's result, not the unfiltered history (0)
//   RX_VK_RT_GI_STABLE=1          a measure: how much the light changes a frame where the same surface is seen, logged (0)
//   RX_VK_RT_GI_FORGET=<frames>   the remembered light is forgotten a slice a frame, all of it in that many (1800: 30 s; 0: never)
//   RX_VK_RT_GI_CACHE=0           a hit the screen does not show takes the screen's blurred colour (default 1: what that place
//                                 shone with when the camera last saw it, rt_gi_cache.comp: the second bounce. Deku Tree: +39 % for +22 %)
//   RX_VK_RT_GI_TRACE=screen|tlas the rays: against the depth buffer, or the top level (default: the top level when there is one)
//   RX_VK_RT_GI_WAY=inject|composite|both   inject (default): in the lighting programs; composite: over the lit colour
//   RX_VK_RT_DEBUG=gi|gi_raw|gi_normal|gi_frames|gi_hits|gi_scale|gi_added   a picture instead of the scene (rt_gi_apply.comp)
//   RX_VK_RT_GI_AREA=<map>        the game's map (KokiriForest_Child ...): its row of strength and ray length (area_set)
//   RX_VK_RT_GI_PROBE=<frames>    every that many frames the game's light block is logged (the sun, the hemisphere's colours)
//   RX_VK_RT_GI_CTL=<file>        a test's switches while the game runs: the file is read once a frame, its words are
//                                 off | on, view=<a debug picture's name, or none>, strength=<x>, region=<n>, add=<x>,
//                                 replace=<x>, occlude=<x>, near=<m>, length=<m>, rays=<n>, history=<frames>, filter=<n>,
//                                 trace=screen|tlas|auto, cache=0|1, forget=<frames>, area=<map>,
//                                 steps=<n>, kernel=3|5, hold=<x>, feedback=0|1
//                                 (results/gi/gi_run.py: pictures of one place with and without)
// Off and free without the bit: no module is changed, no set made, and each hook is one load.
#include "vk_rt.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include "rt_gi_spirv.h"
#include "vk_gprof.h"   // (RX_VK_PASS_TIMING: a span per pass, so the report names them)
#include "rt_toggle.h"   // (the Ray tracing: show row and its key)
#include "rt_views.h"    // (the Ray tracing: view row and its key)
#include "vk_menu.h"    // (menu_ask_cheat_action: the control file's clock=)
#include "rt_look.h"    // (ours: the Bounce light strength row)
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_gi_apply_comp_spv.h"
#include "shaders/rt_gi_atrous_comp_spv.h"
#include "shaders/rt_gi_cache_comp_spv.h"
#include "shaders/rt_gi_stable_comp_spv.h"
#include "shaders/rt_gi_capture_comp_spv.h"
#include "shaders/rt_gi_temporal_comp_spv.h"
#include "shaders/rt_gi_trace_comp_spv.h"
#include "shaders/rt_gi_trace_full_comp_spv.h"
#include "shaders/rt_gi_trace_rq_comp_spv.h"
#include "vk_rt_hit.h"   // (the cut-outs' bits, where the device has no micromaps)
#include "vk_rt_alphax.h"   // (ours, not #727's: and their exact test in the game's texture)
#include "vk_rt_di.h"   // (ours, not #727's: the lantern lights added to the added term)
#include "vk_rt_gi_hit.h"   // (ours, not #727's: RX_VK_RT_GI_HIT, the hit's colour and our lights)
#include "shaders/rt_gi_upsample_comp_spv.h"

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt {
namespace {

constexpr uint64_t kFog = 0x1a7482c0ec9991eaull;   // (the fog's composite: the opaque scene is lit before its first draw)

float env_float(const char* name, float otherwise, float lo, float hi) {
    const char* e = getenv(name);
    return std::clamp(e && *e ? (float)atof(e) : otherwise, lo, hi);
}
int env_int(const char* name, int otherwise, int lo, int hi) {
    const char* e = getenv(name);
    return std::clamp(e && *e ? atoi(e) : otherwise, lo, hi);
}
bool env_is(const char* name, const char* value) {
    const char* e = getenv(name);
    return e && !strcmp(e, value);
}

struct Tune {
    // (1 ray and the 3 x 3 filter: the passes 0.94 ms at 4K on an RTX 5090, Kokiri, against 1.68 with 2 rays and 5 x 5;
    // the change a frame where the same surface is seen stays within the run's spread: still 7.0 % against 6.4, turning
    // 14 to 16 % against 11 to 15, the lit colour's own 13 to 21 %)
    int rays = env_int("RX_VK_RT_GI_RAYS", 1, 1, 16);
    int steps = env_int("RX_VK_RT_GI_STEPS", 16, 4, 64);
    int filter = env_int("RX_VK_RT_GI_FILTER", 4, 0, 6);
    int kernel = env_int("RX_VK_RT_GI_KERNEL", 3, 3, 5);   // (the filter's kernel: 5 x 5 or 3 x 3 taps)
    float length = env_float("RX_VK_RT_GI_LENGTH", 8.0f, 0.1f, 1000.0f);
    float strength = env_float("RX_VK_RT_GI_STRENGTH", 1.0f, 0.0f, 64.0f);
    const char *strength_text = getenv("RX_VK_RT_GI_STRENGTH");   // (ours, rt_look.h: the switch's or the control file's strength is over the Bounce light strength row)
    bool strength_named = strength_text && *strength_text;   // (ours, rt_look.h: a value switch, so an empty value names nothing and 0 is a strength)
    float add = env_float("RX_VK_RT_GI_ADD", 2.0f, 0.0f, 64.0f);
    float replace = env_float("RX_VK_RT_GI_REPLACE", 0.0f, 0.0f, 1.0f);
    float occlude = env_float("RX_VK_RT_GI_OCCLUDE", 0.0f, 0.0f, 1.0f);
    int region = env_int("RX_VK_RT_GI_REGION", 7, 3, 9);
    float near_reach = env_float("RX_VK_RT_GI_NEAR", 0.0f, 0.0f, 100.0f);
    // (a hit nearer than this, world units, counts for nothing, neither light nor cover, fading in by twice it: the rays of a
    // clump (hair cards, fronds) end on the clump a few centimetres off and brought back its own sunlit colour, which over a
    // dimmer region lit Link's hair bright orange in specks (the user's test, 2026-11-15). Short enough that a corner's
    // contact bounce stays. 0: every hit counts, as before)
    float self_reach = env_float("RX_VK_RT_GI_SELF", 0.15f, 0.0f, 10.0f);
    float history = env_float("RX_VK_RT_GI_HISTORY", 32.0f, 1.0f, 255.0f);
    float thickness = env_float("RX_VK_RT_GI_THICKNESS", 0.05f, 0.001f, 1.0f);
    float ceiling = env_float("RX_VK_RT_GI_CLAMP", 8.0f, 0.01f, 65000.0f);
    float fallback = env_float("RX_VK_RT_GI_FALLBACK", 0.5f, 0.0f, 1.0f);
    bool inject = !env_is("RX_VK_RT_GI_WAY", "composite");
    bool composite = env_is("RX_VK_RT_GI_WAY", "composite") || env_is("RX_VK_RT_GI_WAY", "both");
    // (1: a ray that ends on what the screen does not show brings back what that place shone with when the camera last saw it,
    // rt_gi_cache.comp: the second bounce of a room whose lit wall is behind the camera. 0: the screen's blurred colour)
    int cache = env_int("RX_VK_RT_GI_CACHE", 1, 0, 1);
    // (the remembered light is forgotten a slice a frame, the whole of it in this many frames: a place seen again is
    // written again at once, one out of view falls back to the screen's guess, so a door opened since or another hour
    // does not linger. 0: never)
    int forget = env_int("RX_VK_RT_GI_FORGET", 1800, 0, 1 << 20);
    // (a measure, off by default: how much the bounce light changes a frame where the camera sees the same surface, beside
    // the lit colour's own change, logged every 60 frames: rt_gi_stable.comp)
    bool stable = env_int("RX_VK_RT_GI_STABLE", 0, 0, 1) != 0;
    // (how wide the range the history is held to round this frame's rays is, times its default: two deviations, never
    // under a quarter of their mean. 0: not held)
    float clamp = env_float("RX_VK_RT_GI_HOLD", 1.0f, 0.0f, 16.0f);
    // (1: the first filter step's result is what the next frame gathers onto, not the unfiltered history)
    int feedback = env_int("RX_VK_RT_GI_FEEDBACK", 0, 0, 1);
    int trace = env_is("RX_VK_RT_GI_TRACE", "screen") ? 1 : env_is("RX_VK_RT_GI_TRACE", "tlas") ? 2 : 0;
    int debug = -1;   // (rt_gi_apply.comp's pc.view)
    bool off = false;   // (RX_VK_RT_GI_CTL's off: the lit programs sample the black texel, the passes do not run)
    static int view_of(const char* name) {
        static const char* const names[] = {"gi", "gi_raw", "gi_normal", "gi_frames", "gi_hits", "gi_scale", "gi_added"};
        for (int i = 0; i < 7; i++)
            if (!strcmp(name, names[i])) return i;
        return -1;
    }
    Tune() { debug = view_of(debug_view()); }
};
void area_set(Tune& t, const char* map);
Tune& tune_now() {
    static Tune t;
    static const bool once = [] {
        if (const char* a = getenv("RX_VK_RT_GI_AREA"); a && *a) area_set(t, a);
        return true;
    }();
    (void)once;
    return t;
}
const Tune& tune() { return tune_now(); }

/// Strength and ray length by the game's map, as the Reddit build was tuned by area. The renderer is not told the map (the
/// host knows it, hos_oot_current_map, but gives the back end no call for it: vk_api.h would need one, and the executable a
/// build), so the name comes from RX_VK_RT_GI_AREA=<map> or RX_VK_RT_GI_CTL's area=<map> (results/gi/gi_run.py passes the
/// control bridge's). Matched by its start, so _Child and _Adult share a row; a map not listed keeps the switches' values.
/// Measured rows (linear scene colour before the fog, on over off): Kokiri +11 % at 2; the Deku Tree +26 % at 2 and +16 %
/// at 1, no overbright seen, 1.5 kept it nearer the outdoors' gain; Kakariko +3 % at 1. The others are not measured.
void area_set(Tune& t, const char* map) {
    static const struct { const char* map; float add, length; bool measured; } rows[] = {
        {"KokiriForest", 2.0f, 8.0f, true},    {"InsideTheDekuTree", 1.5f, 8.0f, true}, {"KakarikoVillage", 3.0f, 10.0f, false},
        {"HyruleField", 2.0f, 12.0f, false},  {"LinkHouse", 1.5f, 6.0f, false}, {"DeathMountainTrail", 2.0f, 8.0f, true},
    };
    for (const auto& r : rows)
        if (!strncmp(map, r.map, strlen(r.map))) {
            t.add = r.add, t.length = r.length;
            logf("vk: rt gi: area %s: add %.1f, rays %.0f m%s", map, r.add, r.length, r.measured ? "" : " (not measured)");
            return;
        }
}

/// The area told from inside the renderer (no call added to vk_api.h for it): the program that draws
/// last into the light mask before the lighting, the mask's combine, is another one in each kind of place (Kokiri Forest
/// d8180bd8c6ecc77b, Hyrule Field 590952439f58fc96, Inside the Deku Tree 02ae25f1d5797f30: docs/ray-tracing.md). Its key picks
/// the row; one not listed is logged once, for the table, and keeps the switches' values. RX_VK_RT_GI_AREA goes over it.
/// Learnt by teleporting (RX_VK_MESH_SHADERS=compute): it tells the KIND of place, not the map. Kakariko Village
/// keeps Kokiri's d818.. (so the village takes the forest's row: both sunlit ground under cover), Lake Hylia has the
/// field's 5909.., and the Deku Tree's entrance gave 4e7f9b152519b671 where mask's run saw 02ae..: both are its row
void area_by_mask(Tune& t, uint64_t key) {
    static const bool fixed = getenv("RX_VK_RT_GI_AREA") && *getenv("RX_VK_RT_GI_AREA");
    static const struct { uint64_t key; const char* map; } rows[] = {
        {0xd8180bd8c6ecc77bull, "KokiriForest"}, {0x590952439f58fc96ull, "HyruleField"}, {0x02ae25f1d5797f30ull, "InsideTheDekuTree"},
        {0x4e7f9b152519b671ull, "InsideTheDekuTree"},   // (also Zora's Domain and Dodongo's Cavern: the same kind)
        {0xa3dbbb6cb2054ed3ull, "DeathMountainTrail"},  // (a rock canyon in full sun: Kokiri's numbers, +11 % measured)
    };
    logf("vk: rt gi: the light mask's last program is now %016llx", (unsigned long long)key);
    if (fixed) return;
    for (const auto& r : rows)
        if (r.key == key) return area_set(t, r.map);
    // (a kind of place not in the table: the switches' own values, not the last area's)
    const Tune fresh;
    t.add = fresh.add, t.length = fresh.length;
    logf("vk: rt gi: no area row for it: add %.1f, rays %.0f m", t.add, t.length);
}

/// RX_VK_RT_GI_CTL=<file>: the file's words over the switches, once a frame (a test's: nothing is read without it)
void read_ctl() {
    static const char* const path = getenv("RX_VK_RT_GI_CTL");
    if (!path || !*path) return;
    char text[256]{};
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    static std::string last;
    if (last == std::string(text, n)) return;
    last.assign(text, n);
    Tune& t = tune_now();
    static const char* const gaps = " \r\n\t";
    for (char* w = strtok(text, gaps); w; w = strtok(nullptr, gaps)) {
        if (!strcmp(w, "off")) t.off = true;
        else if (!strcmp(w, "on")) t.off = false;
        else if (!strncmp(w, "view=", 5)) t.debug = Tune::view_of(w + 5);
        else if (!strncmp(w, "strength=", 9)) t.strength = std::clamp((float)atof(w + 9), 0.0f, 64.0f), t.strength_named = true;
        else if (!strncmp(w, "replace=", 8)) t.replace = std::clamp((float)atof(w + 8), 0.0f, 1.0f);
        else if (!strncmp(w, "occlude=", 8)) t.occlude = std::clamp((float)atof(w + 8), 0.0f, 1.0f);
        else if (!strncmp(w, "region=", 7)) t.region = std::clamp(atoi(w + 7), 3, 9);
        else if (!strncmp(w, "add=", 4)) t.add = std::clamp((float)atof(w + 4), 0.0f, 64.0f);
        else if (!strncmp(w, "near=", 5)) t.near_reach = std::clamp((float)atof(w + 5), 0.0f, 100.0f);
        else if (!strncmp(w, "self=", 5)) t.self_reach = std::clamp((float)atof(w + 5), 0.0f, 10.0f);
        else if (!strncmp(w, "area=", 5)) area_set(t, w + 5);
        else if (!strncmp(w, "clock=", 6)) {   // (a test's: the world clock set to that hour once, as the Cheats page does)
            static int asked = -1;
            const int hour = std::clamp(atoi(w + 6), 0, 23);
            if (hour != asked) asked = hour, menu_ask_cheat_action(100 + hour), logf("vk: rt gi: the world clock asked to %02d:00", hour);
        }
        else if (!strncmp(w, "trace=", 6)) t.trace = !strcmp(w + 6, "screen") ? 1 : !strcmp(w + 6, "tlas") ? 2 : 0;
        else if (!strncmp(w, "length=", 7)) t.length = std::clamp((float)atof(w + 7), 0.1f, 1000.0f);
        else if (!strncmp(w, "rays=", 5)) t.rays = std::clamp(atoi(w + 5), 1, 16);
        else if (!strncmp(w, "kernel=", 7)) t.kernel = atoi(w + 7) >= 5 ? 5 : 3;
        else if (!strncmp(w, "steps=", 6)) t.steps = std::clamp(atoi(w + 6), 4, 64);
        else if (!strncmp(w, "cache=", 6)) t.cache = atoi(w + 6) != 0;
        else if (!strncmp(w, "hold=", 5)) t.clamp = std::clamp((float)atof(w + 5), 0.0f, 16.0f);
        else if (!strncmp(w, "feedback=", 9)) t.feedback = atoi(w + 9) != 0;
        else if (!strncmp(w, "forget=", 7)) t.forget = std::max(0, atoi(w + 7));
        else if (!strncmp(w, "history=", 8)) t.history = std::clamp((float)atof(w + 8), 1.0f, 255.0f);
        else if (!strncmp(w, "filter=", 7)) t.filter = std::clamp(atoi(w + 7), 0, 6);
        else if (gihit::ctl_word(w)) {}   // (ours, not #727's: hit=, hitlights=, hitrays=, hitops=, hitlod=)
    }
    logf("vk: rt gi: switches now: %s, view %d, strength %.2f (region %d), add %.2f less %.2f of its mean, occlude %.2f, near %.1f, "
         "length %.1f, rays %d, history %.0f, filter %d, self %.2f", t.off ? "off" : "on", t.debug, t.strength, t.region, t.add, t.replace,
         t.occlude, t.near_reach, t.length, t.rays, t.history, t.filter, t.self_reach);
}
bool gi_on() { return (mode() & kGI) != 0; }
/// The game's own picture: the control file's off, or the Ray tracing: show row (rt_toggle.h)
bool off() { return tune().off || hidden(mode(), opts.rt_shown); }

/// rt_gi_*.comp's frame block (std140; the matrices row major, as rt::View has them)
struct FrameBlock {
    float inv_view_proj[16], view_proj[16], prev_view_proj[16];
    float eye[4], size[4], half_size[4], ray[4], tune[4], depth_k[4], more[4], sun[4];
    int32_t count[4];
};
constexpr uint32_t kStableSlots = 4;   // (a slot is read three frames after it was written)
constexpr uint64_t kCells = 1u << 20;   // (16 MB: cells of half a metre, what the camera has seen)
constexpr uint32_t kBlockSlots = 16, kBlockStride = 512;   // (a slot a frame, in turn: a frame's is read after later ones are written)
static_assert(sizeof(FrameBlock) <= kBlockStride);

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView view = VK_NULL_HANDLE;     // (all its levels)
    VkImageView level0 = VK_NULL_HANDLE;   // (the first alone, to store into; the same view when it has one level)
    uint32_t width = 0, height = 0, levels = 0;
};
struct Pipe {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    bool textures = false;   // (ours, not #727's: the layout has the bindless table of textures as its set 1, rt_alpha.glsl's EXACT)
};

struct State {
    std::mutex mu;
    // made once
    bool tried = false, ready = false;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;   // (the lighting programs' set 1: two combined image samplers)
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set_none = VK_NULL_HANDLE, set_light = VK_NULL_HANDLE;
    VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;
    Pipe trace, trace_rq, temporal, atrous, upsample, capture, apply, cache, stable;
    Pipe trace_hit;                 // (ours, not #727's: trace_rq with the hit's colour and the grid's lights, RX_VK_RT_GI_HIT: made when first wanted)
    bool hit_pipe_tried = false, hit_exact = false;
    Image light_before, lit_before, added_before;   // (RX_VK_RT_GI_STABLE: the frame before's filtered light, lit colour, added term)
    VkBuffer sums = VK_NULL_HANDLE;    // (RX_VK_RT_GI_STABLE: kStableSlots slots of 2 vec4 a workgroup, host-visible)
    VmaAllocation sums_memory = nullptr;
    float* sums_at = nullptr;
    uint32_t stable_groups = 0, stable_slot = 0, stable_frames = 0;
    double stable_total[7] = {};
    VkBuffer cells = VK_NULL_HANDLE;   // (rt_gi_cache.comp's memory: kCells vec4)
    VmaAllocation cells_memory = nullptr;
    uint64_t block_offset = 0;         // (this frame's block, for the passes after the lighting)
    uint64_t forget_at = 0;            // (the next slot of the cells the rolling forget clears)
    VkBuffer block = VK_NULL_HANDLE;
    VmaAllocation block_memory = nullptr;
    uint8_t* block_at = nullptr;
    uint32_t block_slot = 0;
    Image none_scale, none_added;       // (1 x 1, white and black: what the lit programs sample when they do not draw the scene)
    // the scene's size
    uint32_t width = 0, height = 0;     // (the scene's; the passes' is half, rounded up)
    Image radiance, gbuf[2], raw, history[2], frames[2], filtered[2], mean, light, added;   // (light: the scale)
    VkImageView final_light = VK_NULL_HANDLE;   // (the filter's last result this frame, for the debug pictures)
    uint32_t turn = 0;                  // (gbuf[turn], history[turn] and frames[turn] are this frame's)
    std::vector<std::pair<Image, uint64_t>> dead;   // (images of another size, and the frame they were let go at)
    // views of the game's textures (the scene's depth and colour), dropped when a texture goes
    std::map<std::tuple<VkImage, uint32_t, uint32_t, uint32_t>, VkImageView> views;
    std::vector<std::pair<VkImageView, uint64_t>> dead_views;
    uint64_t views_gen = 0;
    // the frame
    uint64_t frame = ~0ull;
    bool computed = false, light_ok = false, captured = false, lit_started = false, fog_seen = false, fog_before = false;
    Texture* scene = nullptr;           // (the scene's colour target: where the frame before's lit draws went)
    uint32_t scene_id = 0;
    Texture* lit = nullptr;             // (this frame's lit draws' target, for the capture)
    uint32_t lit_level = 0, lit_layer = 0;
    uint64_t lit_gen = 0;
    struct Vote { Texture* tex; uint32_t id; int draws; } votes[4]{};
    uint64_t mask_key = 0, area_key = 0;   // (the last program that drew into the light mask this frame; the one the area was taken from)
    uint64_t computed_frame = 0, captured_frame = 0;   // (the last frames those were done at: is there a frame before?)
    // the log
    std::atomic<int64_t> patched{0}, modules{0};
    int told = 0;
};
State& st() {
    static State& s = *new State;
    return s;
}

void barrier_new(VkCommandBuffer cmd, VkImage image, uint32_t levels) {
    VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask = VK_PIPELINE_STAGE_2_NONE, ib.srcAccessMask = VK_ACCESS_2_NONE;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image, ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &ib;
    vkCmdPipelineBarrier2(cmd, &di);
}

/// An image of ours: in the general layout from the start (as every image of the replay), and black (or of fill)
bool make_image(VkCommandBuffer cmd, Image& im, VkFormat format, uint32_t width, uint32_t height, uint32_t levels, float fill = 0.0f) {
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D, ic.format = format, ic.extent = {width, height, 1}, ic.mipLevels = levels, ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!create_image(ic, im.image, im.memory)) return false;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = im.image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = format;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    if (vkCreateImageView(dev.device, &vc, nullptr, &im.view) != VK_SUCCESS) return false;
    im.level0 = im.view;
    if (levels > 1) {
        vc.subresourceRange.levelCount = 1;
        if (vkCreateImageView(dev.device, &vc, nullptr, &im.level0) != VK_SUCCESS) return false;
    }
    im.width = width, im.height = height, im.levels = levels;
    barrier_new(cmd, im.image, levels);
    const VkClearColorValue colour{{fill, fill, fill, fill}};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &colour, 1, &all);
    return true;
}
void let_go(State& k, Image& im) {
    if (im.image) k.dead.push_back({im, texture_frame_no()});
    im = Image{};
}
/// (once a frame) what was let go 8 presents ago is destroyed: every recording that named it is done
void free_dead(State& k) {
    const uint64_t now = texture_frame_no();
    for (size_t i = 0; i < k.dead.size();) {
        if (now - k.dead[i].second < 8) { i++; continue; }
        const Image& im = k.dead[i].first;
        if (im.level0 && im.level0 != im.view) vkDestroyImageView(dev.device, im.level0, nullptr);
        if (im.view) vkDestroyImageView(dev.device, im.view, nullptr);
        destroy_image(im.image, im.memory);
        k.dead.erase(k.dead.begin() + (ptrdiff_t)i);
    }
    for (size_t i = 0; i < k.dead_views.size();) {
        if (now - k.dead_views[i].second < 8) { i++; continue; }
        vkDestroyImageView(dev.device, k.dead_views[i].first, nullptr);
        k.dead_views.erase(k.dead_views.begin() + (ptrdiff_t)i);
    }
}

/// A view of one of the game's textures (its depth or colour, one level and layer). Kept by the image's handle, so they all
/// go when any texture does: a handle may then be another image's
VkImageView game_view(State& k, const Texture* tex, VkImageAspectFlags aspect, uint32_t level, uint32_t layer) {
    const uint64_t gen = texture_destroy_generation();
    if (gen != k.views_gen) {
        for (const auto& v : k.views) k.dead_views.push_back({v.second, texture_frame_no()});
        k.views.clear(), k.views_gen = gen;
    }
    VkImageView& v = k.views[{tex->image, (uint32_t)aspect, level, layer}];
    if (!v) {
        VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vc.image = tex->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = tex->format;
        vc.subresourceRange = {aspect, level, 1, layer, 1};
        if (vkCreateImageView(dev.device, &vc, nullptr, &v) != VK_SUCCESS) v = VK_NULL_HANDLE;
    }
    return v;
}

bool make_pipe(Pipe& p, const uint32_t* code, size_t bytes, const std::vector<VkDescriptorType>& bindings, uint32_t push, bool textures = false) {
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (size_t i = 0; i < bindings.size(); i++) b.push_back({(uint32_t)i, bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = (uint32_t)b.size(), li.pBindings = b.data();
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkDescriptorSetLayout sets[2] = {set, alphax::texture_layout()};
    pi.setLayoutCount = textures ? 2 : 1, pi.pSetLayouts = sets, p.textures = textures;
    if (push) pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &p.layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes, mi.pCode = code;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = p.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipeline) != VK_SUCCESS) p.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    return p.pipeline != VK_NULL_HANDLE;
}

/// (ours, not #727's) The ray query pass with the hit's colour and the grid's lights, for the build this device and scene need (the bindings are trace_rq's, then rt::gihit's six). False: not made, said
bool make_hit_pipe(State& k) {
    if (k.trace_hit.pipeline) return true;
    if (k.hit_pipe_tried) return false;
    k.hit_pipe_tried = true;
    const VkDescriptorType U = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const bool alpha = scene_alpha(), exact = alpha && alphax::variants(), fetch = scene_position_fetch(), full = scene_cuts() && fetch;
    size_t words = 0;
    const uint32_t* code = gihit::shader(alpha, exact, full, fetch, &words);
    std::vector<VkDescriptorType> b = {U, S, S, S, I, I, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, B, B};
    if (alpha) b.insert(b.end(), exact ? 3 : 2, B);
    for (int i = 0; i < gihit::Frame::kBindings; i++) b.push_back(gihit::binding_types()[i]);
    if (!code || !make_pipe(k.trace_hit, code, words * 4, b, 0, true)) return logf("vk: rt gi hit: the pass's pipeline was not made: the bounce light's rays are as they were"), false;
    k.hit_exact = exact;
    logf("vk: rt gi hit: the pass's pipeline is made (%s%s%s)", exact ? "cut-outs by their bits and the exact test" : alpha ? "cut-outs by their bits" : full ? "micromaps and position fetch" : "the plain top level",
         fetch && !full ? ", position fetch" : "", gihit::lite() && exact && fetch ? ", without the recipe" : "");
    return true;
}

/// The lighting programs' set 1 (k.mu held): made on its own, as a program's layout may be made before any draw
bool make_set_layout(State& k) {
    if (k.set_layout) return true;
    const VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2, li.pBindings = b;
    return vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &k.set_layout) == VK_SUCCESS;
}

VkDescriptorSet make_set(State& k, VkImageView scale, VkImageView added) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = k.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &k.set_layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(dev.device, &ai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    const VkDescriptorImageInfo info[2] = {{k.linear, scale, VK_IMAGE_LAYOUT_GENERAL}, {k.linear, added, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet w[2]{};
    for (uint32_t i = 0; i < 2; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstSet = set, w[i].dstBinding = i, w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[i].pImageInfo = &info[i];
    }
    vkUpdateDescriptorSets(dev.device, 2, w, 0, nullptr);
    return set;
}

/// Everything that does not depend on the scene's size (k.mu held; outside a pass: the black texel is cleared here)
bool make_once(VkCommandBuffer cmd, State& k) {
    if (k.tried) return k.ready;
    k.tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return logf("vk: rt gi: no push descriptors: off"), false;
    if (!make_set_layout(k)) return false;
    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(dev.device, &sc, nullptr, &k.nearest) != VK_SUCCESS) return false;
    sc.magFilter = sc.minFilter = VK_FILTER_LINEAR, sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    if (vkCreateSampler(dev.device, &sc, nullptr, &k.linear) != VK_SUCCESS) return false;
    // (a set for the black texel and one for each size the scene takes: a set in a recording is never written again)
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 128};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets = 64, pc.poolSizeCount = 1, pc.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev.device, &pc, nullptr, &k.pool) != VK_SUCCESS) return false;
    void* at = nullptr;
    if (!create_buffer((uint64_t)kBlockSlots * kBlockStride, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.block, k.block_memory, &at) || !at)
        return false;
    k.block_at = (uint8_t*)at;
    const VkDescriptorType U = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                           I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const bool ok = make_pipe(k.trace, RT_GI_TRACE_COMP_SPV, sizeof RT_GI_TRACE_COMP_SPV, {U, S, S, S, I, I}, 0) &&
                    make_pipe(k.temporal, RT_GI_TEMPORAL_COMP_SPV, sizeof RT_GI_TEMPORAL_COMP_SPV, {U, S, S, S, S, I, S, I}, 0) &&
                    make_pipe(k.atrous, RT_GI_ATROUS_COMP_SPV, sizeof RT_GI_ATROUS_COMP_SPV, {U, S, S, I}, 8) &&
                    make_pipe(k.upsample, RT_GI_UPSAMPLE_COMP_SPV, sizeof RT_GI_UPSAMPLE_COMP_SPV, {U, S, S, S, I, S, I}, 0) &&
                    make_pipe(k.capture, RT_GI_CAPTURE_COMP_SPV, sizeof RT_GI_CAPTURE_COMP_SPV, {S, I}, 12) &&
                    make_pipe(k.apply, RT_GI_APPLY_COMP_SPV, sizeof RT_GI_APPLY_COMP_SPV, {S, S, S, I}, 24);
    if (!ok) return logf("vk: rt gi: a pipeline was not made: off"), false;
    {   // (the remembered light: zeros, so no cell is anyone's yet)
        void* at_cells = nullptr;
        if (!create_buffer(kCells * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, k.cells, k.cells_memory,
                           &at_cells) ||
            !make_pipe(k.cache, RT_GI_CACHE_COMP_SPV, sizeof RT_GI_CACHE_COMP_SPV, {U, S, S, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER}, 0))
            return logf("vk: rt gi: the remembered light's buffer or pass was not made: off"), false;
        vkCmdFillBuffer(cmd, k.cells, 0, VK_WHOLE_SIZE, 0);
    }
    // (the full module, with the cards cut by their alpha, the world out of view and a hit's own face, only where the device
    // has opacity micromaps and position fetch: a module that declares those extensions is not made elsewhere)
    const bool full = scene_cuts() && scene_position_fetch();
    // (no micromaps and RX_VK_RT_ALPHA: the build that tests the cut-outs' bits in its rays, with two more buffers: the table and the bits)
    size_t alpha_words = 0;
    const uint32_t* exact_code = scene_alpha() ? alphax::gi_shader(scene_position_fetch(), &alpha_words) : nullptr;   // (ours, not #727's: also the texture where the bits cover)
    const uint32_t* alpha_code = exact_code ? exact_code : scene_alpha() ? hit::gi_shader(scene_position_fetch(), &alpha_words) : nullptr;
    std::vector<VkDescriptorType> rq_bindings = {U, S, S, S, I, I, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    if (alpha_code) rq_bindings.insert(rq_bindings.end(), exact_code ? 3 : 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    if (scene_supported() && tune().trace != 1 &&
        !make_pipe(k.trace_rq, alpha_code ? alpha_code : full ? RT_GI_TRACE_FULL_COMP_SPV : RT_GI_TRACE_RQ_COMP_SPV,
                   alpha_code ? alpha_words * 4 : full ? sizeof RT_GI_TRACE_FULL_COMP_SPV : sizeof RT_GI_TRACE_RQ_COMP_SPV, rq_bindings, 0, exact_code != nullptr))
        logf("vk: rt gi: the ray query pipeline was not made: rays against the depth buffer");
    if (!make_image(cmd, k.none_scale, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 1.0f) ||
        !make_image(cmd, k.none_added, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1))
        return false;
    k.set_none = make_set(k, k.none_scale.view, k.none_added.view);
    if (!k.set_none) return false;
    const Tune& t = tune();
    logf("vk: rt gi: on: %d rays a half-size pixel, %.1f m, the ambient scaled by the light over its regional mean (strength %.2f), "
         "%.2f of it added, history %.0f frames, %d filter steps, %s%s%s",
         t.rays, t.length, t.strength, t.add, t.history, t.filter, t.inject ? "in the lighting programs" : "over the lit colour",
         t.composite && t.inject ? " and over the lit colour" : "", t.debug >= 0 ? ", a debug picture" : "");
    return k.ready = true;
}

/// The images of the scene's size (k.mu held; outside a pass)
bool make_sized(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height) {
    if (k.width == width && k.height == height && k.light.image) return true;
    for (Image* im : {&k.radiance, &k.gbuf[0], &k.gbuf[1], &k.raw, &k.history[0], &k.history[1], &k.frames[0], &k.frames[1],
                      &k.filtered[0], &k.filtered[1], &k.mean, &k.light, &k.added, &k.light_before, &k.lit_before, &k.added_before})
        let_go(k, *im);
    k.width = k.height = 0, k.set_light = VK_NULL_HANDLE, k.computed_frame = k.captured_frame = 0;
    const uint32_t hw = (width + 1) / 2, hh = (height + 1) / 2;
    uint32_t levels = 1, all_levels = 1;   // (the lit colour's: 8 at most; the mean's: down to one texel, the whole picture's)
    while (levels < 8 && (std::min(hw, hh) >> levels) > 0) levels++;
    while ((std::max(hw, hh) >> all_levels) > 0) all_levels++;
    const VkFormat half = VK_FORMAT_R16G16B16A16_SFLOAT;
    const bool ok = make_image(cmd, k.radiance, half, hw, hh, levels) &&
                    make_image(cmd, k.gbuf[0], VK_FORMAT_R32G32B32A32_SFLOAT, hw, hh, 1) &&
                    make_image(cmd, k.gbuf[1], VK_FORMAT_R32G32B32A32_SFLOAT, hw, hh, 1) && make_image(cmd, k.raw, half, hw, hh, 1) &&
                    make_image(cmd, k.history[0], half, hw, hh, 1) && make_image(cmd, k.history[1], half, hw, hh, 1) &&
                    make_image(cmd, k.frames[0], VK_FORMAT_R16_SFLOAT, hw, hh, 1) &&
                    make_image(cmd, k.frames[1], VK_FORMAT_R16_SFLOAT, hw, hh, 1) &&
                    make_image(cmd, k.filtered[0], half, hw, hh, 1) && make_image(cmd, k.filtered[1], half, hw, hh, 1) &&
                    make_image(cmd, k.mean, half, hw, hh, all_levels) &&
                    make_image(cmd, k.light, half, width, height, 1, 1.0f);
    if (!ok) return logf("vk: rt gi: its images were not made (%ux%u)", width, height), false;
    if (tune().stable) {
        const uint32_t groups = ((hw + 7) / 8) * ((hh + 7) / 8);
        void* at = nullptr;
        // (made once, for a scene of up to 4K or this one, whichever is larger: never let go while a frame may use it)
        static uint32_t room = 0;
        if (k.sums == VK_NULL_HANDLE) {
            room = std::max(groups, 240u * 135u);
            if (!create_buffer((uint64_t)kStableSlots * room * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, k.sums, k.sums_memory, &at) ||
                !at || !make_pipe(k.stable, RT_GI_STABLE_COMP_SPV, sizeof RT_GI_STABLE_COMP_SPV,
                                  {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER}, 4))
                return logf("vk: rt gi: the measure's buffer or pass was not made"), false;
            k.sums_at = (float*)at;
        }
        k.stable_groups = groups, k.stable_frames = 0;
        for (double& v : k.stable_total) v = 0.0;
        // (no images, no measure: capture() asks for lit_before)
        if (groups > room) logf("vk: rt gi: the measure has no room for a scene this large: off");
        else if (!make_image(cmd, k.light_before, half, hw, hh, 1) || !make_image(cmd, k.lit_before, half, hw, hh, 1) ||
                 !make_image(cmd, k.added_before, half, width, height, 1))
            logf("vk: rt gi: the measure's images were not made: off");
    }
    k.set_light = make_set(k, k.light.view, k.none_added.view);
    if (!k.set_light) return false;
    k.width = width, k.height = height;
    logf("vk: rt gi: images for a scene of %ux%u (the passes at %ux%u)", width, height, hw, hh);
    return true;
}

// (the most one pass pushes: the nine of the ray query pass, two for the cut-outs' bits, one for the exact test, six for the hit's colour and lights (rt::gihit::Frame): 18. Counted: an overflow of
// these arrays was a bug of the reflection buffer's pass)
constexpr uint32_t kWrites = 24;
static_assert(9 + 2 + 1 + gihit::Frame::kBindings <= kWrites, "the pass's descriptor writes fit Writes' arrays");
struct Writes {
    VkWriteDescriptorSet w[kWrites]{};
    VkDescriptorImageInfo image[kWrites]{};
    VkDescriptorBufferInfo buffer{};
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    uint32_t n = 0;
    VkWriteDescriptorSet& next(VkDescriptorType type) {
        if (n >= kWrites) n = kWrites - 1, logf("vk: rt gi: more descriptor writes than the pass has room for");   // (never: the static_assert above counts them)
        VkWriteDescriptorSet& x = w[n];
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstBinding = n, x.descriptorCount = 1, x.descriptorType = type;
        return n++, x;
    }
    void block(VkBuffer b, uint64_t offset) {
        buffer = {b, offset, sizeof(FrameBlock)};
        next(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo = &buffer;
    }
    void sampled(VkSampler s, VkImageView v) {
        image[n] = {s, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER).pImageInfo = &image[at];
    }
    void stored(VkImageView v) {
        image[n] = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
        const uint32_t at = n;
        next(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE).pImageInfo = &image[at];
    }
    VkDescriptorBufferInfo kept{};
    void cells(VkBuffer b) {
        kept = {b, 0, VK_WHOLE_SIZE};
        next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &kept;
    }
    VkDescriptorBufferInfo alpha_table{}, alpha_bits{};   // (rt::hit's, for the ray pass of a device with no micromaps)
    void alpha(VkBuffer table, VkBuffer bits) {
        alpha_table = {table, 0, VK_WHOLE_SIZE}, alpha_bits = {bits, 0, VK_WHOLE_SIZE};
        next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &alpha_table;
        next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &alpha_bits;
    }
    VkDescriptorBufferInfo records{};
    void materials(VkBuffer b, VkDeviceSize size) {
        records = {b, 0, size};
        next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &records;
    }
    void structure(VkAccelerationStructureKHR a) {
        tlas = a, as.accelerationStructureCount = 1, as.pAccelerationStructures = &tlas;
        next(VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR).pNext = &as;
    }
    void exact(VkBuffer b) { exact_buffer = {b, 0, VK_WHOLE_SIZE}, next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &exact_buffer; }   // (ours, not #727's)
    VkDescriptorBufferInfo exact_buffer{};
    VkDescriptorBufferInfo hit_buffers[gihit::Frame::kBindings]{};   // (ours, not #727's: the hit's records, residuals, block, lights, grid and counters)
    void hit(const gihit::Frame& f) {
        hit_buffers[0] = {f.records, 0, VK_WHOLE_SIZE}, hit_buffers[1] = {f.resids, 0, VK_WHOLE_SIZE}, hit_buffers[2] = {f.extra, f.extra_offset, 256};
        hit_buffers[3] = {f.lights, 0, f.lights_range}, hit_buffers[4] = {f.grid, 0, f.grid_range}, hit_buffers[5] = {f.counts, 0, VK_WHOLE_SIZE};
        for (int i = 0; i < gihit::Frame::kBindings; i++) next(gihit::binding_types()[i]).pBufferInfo = &hit_buffers[i];
    }
    void run(VkCommandBuffer cmd, const Pipe& p, uint32_t width, uint32_t height, const void* push = nullptr, uint32_t push_size = 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, n, w);
        if (p.textures) alphax::bind_textures(cmd, p.layout);
        if (push_size) vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
        vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    }
};

/// An image's upper levels, each a blit of the one below (its level 0 just written)
void make_levels(VkCommandBuffer cmd, const Image& im) {
    for (uint32_t l = 1; l < im.levels; l++) {
        full_barrier(cmd);
        VkImageBlit b{};
        b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 1};
        b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
        b.srcOffsets[1] = {(int32_t)std::max(1u, im.width >> (l - 1)), (int32_t)std::max(1u, im.height >> (l - 1)), 1};
        b.dstOffsets[1] = {(int32_t)std::max(1u, im.width >> l), (int32_t)std::max(1u, im.height >> l), 1};
        vkCmdBlitImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    }
}

/// This frame's light (k.mu held): the four passes, before the first lit draw into the scene. false: none this frame (the
/// lit programs then sample the black texel, and the picture is the game's own)
bool compute(VkCommandBuffer cmd, State& k) {
    const View& v = view();
    const uint64_t now = texture_frame_no();
    if (!v.valid || v.frame != now || !v.depth || !v.depth->image || v.width < 64 || v.height < 64) return false;
    if (!is_depth_format(v.depth->format) || !(v.depth->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return false;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (!make_once(cmd, k) || !make_sized(cmd, k, v.width, v.height)) return false;
    const VkImageView depth = game_view(k, v.depth, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0);
    if (!depth) return false;
    const Tune& t = tune();
    const uint32_t hw = k.raw.width, hh = k.raw.height;
    // (a frame before to look at: the passes ran and the lit colour was kept in one of the two frames before this one)
    const bool before = k.computed_frame && now - k.computed_frame <= 2 && k.captured_frame && now - k.captured_frame <= 2;
    FrameBlock fb{};
    std::memcpy(fb.inv_view_proj, v.inv_view_proj, sizeof fb.inv_view_proj);
    std::memcpy(fb.view_proj, v.view_proj, sizeof fb.view_proj);
    std::memcpy(fb.prev_view_proj, v.prev_view_proj, sizeof fb.prev_view_proj);
    for (int i = 0; i < 3; i++) fb.eye[i] = v.eye[i];
    fb.eye[3] = t.clamp;
    fb.size[0] = (float)v.width, fb.size[1] = (float)v.height, fb.size[2] = 1.0f / (float)v.width, fb.size[3] = 1.0f / (float)v.height;
    fb.half_size[0] = (float)hw, fb.half_size[1] = (float)hh, fb.half_size[2] = 1.0f / (float)hw, fb.half_size[3] = 1.0f / (float)hh;
    fb.ray[0] = t.length, fb.ray[1] = t.thickness, fb.ray[2] = t.ceiling, fb.ray[3] = t.fallback;
    fb.tune[0] = look::gi_strength(opts.rt_look, t.strength, t.strength_named), fb.tune[1] = t.history, fb.tune[2] = before ? 1.0f : 0.0f, fb.tune[3] = t.replace;
    fb.depth_k[0] = v.proj[10], fb.depth_k[1] = v.proj[11], fb.depth_k[2] = t.near_reach, fb.depth_k[3] = t.occlude;
    fb.count[0] = t.rays, fb.count[1] = t.steps, fb.count[2] = (int32_t)(now & 0xffff), fb.count[3] = t.cache;
    for (int i = 0; i < 3; i++) fb.sun[i] = v.sun[i];
    fb.sun[3] = v.sun_known ? 1.0f : 0.0f;
    fb.more[0] = t.add, fb.more[1] = (float)std::min(t.region, (int)k.mean.levels - 1), fb.more[2] = (float)(k.mean.levels - 1);
    fb.more[3] = t.self_reach;
    if ((t.add > 0.0f || di::wants_added()) && !k.added.image) {   // (the added light's image: made when it is first asked for, and its set with it; ours, not #727's: also for the lantern lights)
        if (make_image(cmd, k.added, VK_FORMAT_R16G16B16A16_SFLOAT, v.width, v.height, 1)) {
            if (const VkDescriptorSet set = make_set(k, k.light.view, k.added.view)) k.set_light = set;
        } else {
            fb.more[0] = 0.0f;
        }
    }
    k.block_slot = (k.block_slot + 1) % kBlockSlots;
    const uint64_t block_at = (uint64_t)k.block_slot * kBlockStride;
    std::memcpy(k.block_at + block_at, &fb, sizeof fb);
    k.block_offset = block_at;

    // (the top level, when the scene part has one this frame: its builds are recorded here, before the barrier)
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    if (k.trace_rq.pipeline && t.trace != 1) tlas = scene_tlas(cmd);
    VkDeviceSize materials_size = 0;
    const VkBuffer materials = tlas ? scene_materials(&materials_size) : VK_NULL_HANDLE;
    if (!materials) tlas = VK_NULL_HANDLE;   // (the ray query pass reads them: without them, the depth buffer alone)
    // (ours, not #727's: the hit's colour and the grid's lights, RX_VK_RT_GI_HIT: the pipeline and every buffer it binds, or the pass as it was, said once)
    gihit::Frame hit_frame;
    const bool hit_use = tlas && k.trace_rq.pipeline && gihit::wanted() && gihit::prepare(cmd, now, hit_frame) && make_hit_pipe(k);
    k.turn ^= 1u;
    const uint32_t cur = k.turn, old = cur ^ 1u;
    full_barrier(cmd);   // (the depth pre-pass's writes, and the frame before's passes)
    {
        GprofSpan timed(cmd, hit_use ? "rt gi: rays (top level + depth, hit colour and lights)" : tlas ? "rt gi: rays (top level + depth)" : "rt gi: rays (depth)");
        Writes w;
        w.block(k.block, block_at);
        w.sampled(k.nearest, depth);
        w.sampled(k.linear, k.radiance.view);
        w.sampled(k.nearest, k.gbuf[old].view);
        w.stored(k.gbuf[cur].view);
        w.stored(k.raw.view);
        if (tlas) w.structure(tlas), w.materials(materials, materials_size), w.cells(k.cells);
        if (tlas && scene_alpha()) w.alpha(hit::table(), hit::bits());
        if (tlas && (hit_use ? k.hit_exact : k.trace_rq.textures)) w.exact(alphax::table());
        if (hit_use) w.hit(hit_frame);   // (ours, not #727's)
        w.run(cmd, hit_use ? k.trace_hit : tlas ? k.trace_rq : k.trace, hw, hh);
    }
    gihit::after(now);   // (ours, not #727's: its counters, its status line)
    full_barrier(cmd);
    {
        GprofSpan timed(cmd, "rt gi: history");
        Writes w;
        w.block(k.block, block_at);
        w.sampled(k.nearest, k.raw.view);
        w.sampled(k.nearest, k.gbuf[cur].view);
        w.sampled(k.nearest, k.gbuf[old].view);
        w.sampled(k.nearest, k.history[old].view);
        w.stored(k.history[cur].view);
        w.sampled(k.nearest, k.frames[old].view);
        w.stored(k.frames[cur].view);
        w.run(cmd, k.temporal, hw, hh);
    }
    full_barrier(cmd);
    const Image* last = &k.history[cur];
    VkImageView filtered = last->view;
    for (int i = 0; i < t.filter; i++) {
        {
            GprofSpan timed(cmd, "rt gi: filter");
            Writes w;
            w.block(k.block, block_at);
            w.sampled(k.nearest, filtered);
            w.sampled(k.nearest, k.gbuf[cur].view);
            w.stored(k.filtered[i & 1].view);
            const int32_t step[2] = {1 << i, t.kernel >= 5 ? 2 : 1};
            w.run(cmd, k.atrous, hw, hh, step, sizeof step);
        }
        full_barrier(cmd);   // (each step reads the one before)
        last = &k.filtered[i & 1], filtered = last->view;
        if (i == 0 && t.feedback) {   // (the next frame gathers onto the first step's result)
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            b.srcOffsets[1] = b.dstOffsets[1] = {(int32_t)hw, (int32_t)hh, 1};
            vkCmdBlitImage(cmd, k.filtered[0].image, VK_IMAGE_LAYOUT_GENERAL, k.history[cur].image, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                           VK_FILTER_NEAREST);
            full_barrier(cmd);
        }
    }
    k.final_light = filtered;
    {   // (the light and the covered share over regions of the picture: the filter's result, and the levels above it)
        GprofSpan timed(cmd, "rt gi: the regions");
        VkImageBlit b{};
        b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = b.dstOffsets[1] = {(int32_t)hw, (int32_t)hh, 1};
        vkCmdBlitImage(cmd, last->image, VK_IMAGE_LAYOUT_GENERAL, k.mean.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
        make_levels(cmd, k.mean);
        full_barrier(cmd);
    }
    {
        GprofSpan timed(cmd, "rt gi: to the scene's size");
        Writes w;
        w.block(k.block, block_at);
        w.sampled(k.nearest, filtered);
        w.sampled(k.nearest, k.gbuf[cur].view);
        w.sampled(k.nearest, depth);
        w.stored(k.light.view);
        w.sampled(k.linear, k.mean.view);
        w.stored(k.added.image ? k.added.view : k.raw.view);   // (not written without RX_VK_RT_GI_ADD: any image of ours)
        w.run(cmd, k.upsample, v.width, v.height);
    }
    if (di::wanted()) {   // (ours, not #727's: the lantern lights' term, added to the added image after the filters and the upsample; vk_rt_di.cpp)
        full_barrier(cmd);
        di::inject(cmd, {&v, depth, k.added.image, k.added.view, fb.more[0] > 0.0f && k.added.image != VK_NULL_HANDLE});
    }
    full_barrier(cmd);   // (before the lit draws sample it)
    k.computed_frame = now;
    if (k.told < 3 || (tlas != VK_NULL_HANDLE) != ((k.told & 0x100) != 0)) {
        k.told = (k.told & 0xff) + 1;
        if (tlas) k.told |= 0x100;
        logf("vk: rt gi: frame %llu: %ux%u, rays %s%s", (unsigned long long)now, hw, hh,
             tlas ? "against the top level" : "against the depth buffer", before ? "" : " (no frame before: no light yet)");
    }
    return true;
}

/// The lit scene kept for the next frame's rays, and what goes over the lit colour (k.mu held; before the fog's composite)
void capture(VkCommandBuffer cmd, State& k, Texture* color, uint32_t level, uint32_t layer) {
    k.captured = true;
    if (!k.ready || !k.light.image || !color || !color->image || color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32) return;
    if (std::max(1u, color->width >> level) != k.width || std::max(1u, color->height >> level) != k.height) return;
    if (!(color->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, level, layer);
    if (!scene) return;
    const Tune& t = tune();
    const uint32_t hw = k.radiance.width, hh = k.radiance.height;
    const bool measure = t.stable && k.light_ok && k.sums && k.lit_before.image;
    auto copy = [&](const Image& from, const Image& to) {   // (level 0, the same size)
        VkImageBlit b{};
        b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = b.dstOffsets[1] = {(int32_t)hw, (int32_t)hh, 1};
        vkCmdBlitImage(cmd, from.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    };
    full_barrier(cmd);   // (the lit draws)
    if (measure) {   // (the frame before's lit colour, before this frame's goes over it)
        copy(k.radiance, k.lit_before);
        full_barrier(cmd);
    }
    {
        GprofSpan timed(cmd, "rt gi: the lit colour kept");
        Writes w;
        w.sampled(k.nearest, scene);
        w.stored(k.radiance.level0);
        const struct { int32_t size[2]; float ceiling; } pc{{(int32_t)hw, (int32_t)hh}, t.ceiling * 4.0f};
        w.run(cmd, k.capture, hw, hh, &pc, sizeof pc);
    }
    make_levels(cmd, k.radiance);
    k.captured_frame = texture_frame_no();
    if (measure) {
        // (what the slot written kStableSlots - 1 frames ago says, added up; then this frame's into the slot after it)
        const uint32_t per = k.stable_groups * 2;
        if (k.stable_frames >= kStableSlots) {
            const float* at = k.sums_at + (size_t)((k.stable_slot + 1) % kStableSlots) * per * 4;
            for (uint32_t g = 0; g < k.stable_groups; g++) {
                for (int c = 0; c < 4; c++) k.stable_total[c] += at[g * 8 + c];
                for (int c = 4; c < 7; c++) k.stable_total[c] += at[g * 8 + c];
            }
            if (k.stable_frames % 60 == 0 && k.stable_total[4] > 0.0) {
                const double* s = k.stable_total;
                logf("vk: rt gi: stable (to frame %llu): a frame, where the same surface was seen (%.0f %% of the texels), the bounce light changes by "
                     "%.2f %% of itself (mean %.4f), the lit colour by %.2f %% (mean %.4f), the added term at the scene's size by %.2f %% (mean %.4f)",
                     (unsigned long long)texture_frame_no(), 100.0 * s[4] / (60.0 * hw * hh), 100.0 * s[0] / std::max(s[1], 1e-9), s[1] / s[4],
                     100.0 * s[2] / std::max(s[3], 1e-9), s[3] / s[4], 100.0 * s[5] / std::max(s[6], 1e-9), s[6] / s[4]);
                for (double& v : k.stable_total) v = 0.0;
            }
        }
        k.stable_slot = (k.stable_slot + 1) % kStableSlots, k.stable_frames++;
        full_barrier(cmd);
        Writes w;
        w.block(k.block, k.block_offset);
        w.sampled(k.nearest, k.gbuf[k.turn].view);
        w.sampled(k.nearest, k.gbuf[k.turn ^ 1].view);
        w.sampled(k.nearest, k.mean.view);
        w.sampled(k.linear, k.light_before.view);
        w.sampled(k.nearest, k.radiance.view);
        w.sampled(k.linear, k.lit_before.view);
        w.cells(k.sums);
        const bool added = k.added.image != VK_NULL_HANDLE;
        w.sampled(k.nearest, added ? k.added.view : k.none_added.view);
        w.sampled(k.linear, k.added_before.view);
        const uint32_t first = k.stable_slot * per;
        w.run(cmd, k.stable, hw, hh, &first, sizeof first);
        full_barrier(cmd);
        copy(k.mean, k.light_before);
        if (added) {
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            b.srcOffsets[1] = b.dstOffsets[1] = {(int32_t)k.width, (int32_t)k.height, 1};
            vkCmdBlitImage(cmd, k.added.image, VK_IMAGE_LAYOUT_GENERAL, k.added_before.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                           VK_FILTER_NEAREST);
        }
    }
    if (k.light_ok) {   // (what the screen shows, remembered by its place: rt_gi_cache.comp. This frame's block and gbuf)
        if (t.forget > 0) {   // (a slice of the cells cleared: their tag 0 matches no cell, so they read as never seen)
            const uint64_t slice = std::max<uint64_t>(1, (kCells + t.forget - 1) / t.forget);
            if (k.forget_at >= kCells) k.forget_at = 0;
            const uint64_t n = std::min(slice, kCells - k.forget_at);
            full_barrier(cmd);
            vkCmdFillBuffer(cmd, k.cells, k.forget_at * 16, n * 16, 0);
            k.forget_at += n;
        }
        full_barrier(cmd);
        GprofSpan timed(cmd, "rt gi: the light remembered");
        Writes w;
        w.block(k.block, k.block_offset);
        w.sampled(k.nearest, k.radiance.level0);
        w.sampled(k.nearest, k.gbuf[k.turn].view);
        w.cells(k.cells);
        w.run(cmd, k.cache, hw, hh);
    }
    // (over the lit colour: the debug pictures, and the composite way)
    if ((t.debug >= 0 || t.composite) && k.light_ok && (color->usage & VK_IMAGE_USAGE_STORAGE_BIT)) {
        full_barrier(cmd);
        Writes w;
        w.sampled(k.nearest, t.debug == 6 ? (k.added.image ? k.added.view : k.none_added.view) : k.light.view);
        w.sampled(k.nearest, t.debug == 1 || t.debug == 4 ? k.raw.view : t.debug == 3 ? k.frames[k.turn].view : k.final_light);
        w.sampled(k.nearest, k.gbuf[k.turn].view);
        w.stored(scene);
        // (the composite's grey: the albedo a lit colour of middle brightness is taken to have)
        const struct { int32_t size[2]; int32_t mode, view; float gain, grey; } pc{
            {(int32_t)k.width, (int32_t)k.height}, t.debug >= 0 ? 1 : 2, std::max(t.debug, 0), 1.0f,
            t.debug == 3 ? t.history : t.debug == 5 ? 0.05f : 0.5f};
        w.run(cmd, k.apply, k.width, k.height, &pc, sizeof pc);
        texture_written(color);   // (no reason: the lit draw that drew it noted its page map, under the ParLock or in the dry pass; this hook holds no ParLock)
    }
    full_barrier(cmd);
}

/// (k.mu held) a new frame: last frame's votes say which target is the scene's colour
void new_frame(State& k, uint64_t now) {
    k.frame = now;
    State::Vote best{};
    for (const State::Vote& v : k.votes)
        if (v.draws > best.draws) best = v;
    if (best.tex) k.scene = best.tex, k.scene_id = best.id;
    for (State::Vote& v : k.votes) v = {};
    k.fog_before = k.fog_seen;
    k.computed = k.light_ok = k.captured = k.lit_started = k.fog_seen = false;
    k.lit = nullptr;
    free_dead(k);
    read_ctl();
    if (const char* v = view_name(kViewPartGI)) tune_now().debug = Tune::view_of(v);   // (the Ray tracing: view row, rt_views.h)
}

/// RX_VK_RT_GI_PROBE=<frames>: every that many frames, the fragment stage's light block of the first lit draw (the 0x4240
/// byte one: docs/ray-tracing.md), logged: the sun's direction and what stands beside it, the ambient's blend, the hemisphere's
/// two colours. For reading what the game lights a map with
void probe_light_block(const NvnState& s, const Program& p) {
    static const int every = env_int("RX_VK_RT_GI_PROBE", 0, 0, 100000);
    if (!every || texture_frame_no() % (uint64_t)every) return;
    for (int i = 0; i < 8; i++) {
        const nvn_p_bind_buf& b = s.ubo[1][i];
        if (!b.addr || b.size != 0x4240) continue;
        float f[0x4c0 / 4];
        if (!memory_read_as_submitted(b.addr, f, sizeof f)) return;
        std::string line;
        char t[40];
        const auto words = [&](uint32_t from, uint32_t count) {
            snprintf(t, sizeof t, " [%#x]", from), line += t;
            for (uint32_t w = 0; w < count; w++) snprintf(t, sizeof t, " %.4g", f[from / 4 + w]), line += t;
        };
        words(0x140, 28), words(0x440, 4), words(0x480, 16);
        logf("vk: rt gi: probe frame %llu, program %016llx, fragment buffer %d:%s", (unsigned long long)texture_frame_no(),
             (unsigned long long)p.key, i, line.c_str());
        return;
    }
}

bool scene_sized(const DrawTargets& at) {
    const View& v = view();
    return at.n && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && v.valid &&
           v.frame == texture_frame_no() && at.width == v.width && at.height == v.height;
}

} // namespace

// ---- the way in: the lit programs' fragment modules, their set 1, and what is bound there ------------------------------

bool gi_patch_fragment(std::vector<uint32_t>& spirv) {
    if (!gi_on() || !tune().inject) return false;
    State& k = st();
    k.modules++;
    std::vector<uint32_t> out;
    if (!rt_gi_spirv::patch(spirv, out)) return false;
    spirv.swap(out);
    const int64_t n = ++k.patched;
    if (n == 1 || n == 100 || n % 2000 == 0)
        logf("vk: rt gi: the bounce light's term added to %lld fragment modules (of %lld read from the program cache or translated)",
             (long long)n, (long long)k.modules.load());
    return true;
}

VkDescriptorSetLayout gi_set_layout() {
    State& k = st();
    std::lock_guard lk(k.mu);
    return make_set_layout(k) ? k.set_layout : VK_NULL_HANDLE;
}

void gi_bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets& at) {
    State& k = st();
    // (no lock: set_none is made before the first draw is recorded (gi_before_draw), and the frame's flags are the
    // recording thread's own)
    VkDescriptorSet set = k.set_none;
    if (k.light_ok && k.set_light && scene_sized(at) && at.color[0] == k.scene && at.color[0]->id == k.scene_id) set = k.set_light;
    if (!set) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, rt_gi_spirv::kSet, 1, &set, 0, nullptr);
}

// ---- the hooks ---------------------------------------------------------------------------------------------------------

void gi_note_draw(const NvnState&, const Program&, const DrawArgs&, const DrawTargets&) {}

/// Before a draw is recorded (the pass may be open: ended here when something is recorded). The frame's light is made
/// before the first lit draw into the scene's colour; the lit colour is kept before the fog's composite
void gi_before_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs&, const DrawTargets& at) {
    if (!gi_on()) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    const uint64_t now = texture_frame_no();
    if (k.frame != now) new_frame(k, now);
    if (!k.tried) {   // (the black texel and the sets, before any lit program draws)
        struct Disturbed {
            ~Disturbed() { descriptors_disturbed(); }
        } disturbed;
        end_pass(cmd);
        make_once(cmd, k);
    }
    if (!k.ready) return;
    const bool lit = p.rt_gi;
    const bool sized = scene_sized(at);
    {   // (the light mask: the RGBA8 target of the scene's size)
        const View& v = view();
        if (at.n && at.color[0] && at.color_format[0] == VK_FORMAT_R8G8B8A8_UNORM && v.valid && v.frame == now &&
            at.width == v.width && at.height == v.height)
            k.mask_key = p.key;
    }
    if (sized && p.rt_gi) {   // (which full-size target the lit draws go to: the scene's colour, for the next frame)
        for (State::Vote& v : k.votes)
            if (v.tex == at.color[0] || !v.tex) {
                v.tex = at.color[0], v.id = at.color[0]->id, v.draws++;
                break;
            }
    }
    // (without the injection there is no lit program to vote: the fog's composite names the scene's colour)
    if (sized && !tune().inject && p.key == kFog) k.scene = at.color[0], k.scene_id = at.color[0]->id;
    const bool scene = sized && at.color[0] == k.scene && at.color[0]->id == k.scene_id;
    if (scene) {
        if (lit && !k.computed) {
            k.computed = true;
            if (k.mask_key && k.mask_key != k.area_key) k.area_key = k.mask_key, area_by_mask(tune_now(), k.mask_key);
            k.light_ok = !off() && compute(cmd, k);
            probe_light_block(s, p);
        }
        if (lit && k.computed) {
            k.lit_started = true, k.lit = at.color[0], k.lit_level = at.color_level[0], k.lit_layer = at.color_layer[0];
            k.lit_gen = texture_destroy_generation();
        }
        if (p.key == kFog) {
            k.fog_seen = true;
            if (!tune().inject && !k.computed) {   // (the composite way alone: no lit program asks for it earlier)
                k.computed = true, k.light_ok = !off() && compute(cmd, k);
                k.lit_started = true;
            }
            if (k.lit_started && !k.captured) capture(cmd, k, at.color[0], at.color_level[0], at.color_layer[0]);
        }
    } else if (k.lit_started && !k.captured && !k.fog_before && k.lit && k.lit_gen == texture_destroy_generation()) {
        // (a map with no fog composite: the game has left the scene's target, the opaque world is lit)
        capture(cmd, k, k.lit, k.lit_level, k.lit_layer);
    }
}

void gi_after_draw(VkCommandBuffer, const NvnState&, const Program&, const DrawArgs&, const DrawTargets&) {}
void gi_after_dispatch(VkCommandBuffer, const NvnState&, const Program&) {}
void gi_present() { di::present(); }   // (ours, not #727's: the lantern lights' status line)

} // namespace mkwvk::rt
