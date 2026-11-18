// Ray-traced specular reflections (vk_rt.h, RX_VK_RT bit 8): water and smooth surfaces reflect the world and
// the characters, where the game's own reflection is one environment cube of the sky and the far terrain.
//
// THE WAY IN (docs/ray-tracing.md has the research). OoT is a forward renderer with no G-buffer: the shading normal (normal map and
// all) and the roughness exist only inside the lit programs' fragment stage, and the water is not even in the depth buffer
// until it is drawn, after the fog. But every lit program, the water's too, ends with the same lookup,
//     specular = textureLod(cube, reflection vector, roughness * L[388])
// whose operands are all a ray needs. So the ray is traced right there: rt_refl_spirv.h links shaders/rt_refl_lookup.frag's
// function into the fragment module when it is made from the program cache (refl_patch_fragment, called from
// vk_progcache.cpp after gi's) and calls it with the lookup's result, vector and roughness; what it returns stands in the
// result's place, and the game weighs it by its own environment BRDF, F0 and occlusion as it did the cube's. One ray a lit
// pixel along its own vector: no noise, no history, nothing a frame late on the surface. Nothing of the shader translator is
// touched, so its stamp and every kept program stay as they are.
// What the function reads is a descriptor set of those programs (refl_set_layout, refl_bind_set: set 1, or 2 where gi's
// term took 1): the frame's block, the scene's top level, the kept picture, the instances' materials, a debug image. For
// a draw into anything but the scene's colour the block says "off" and the lookup is the game's.
//
// THE FRAME.
//   before the first lit draw into the scene's colour: rt::scene_tlas, and the frame's block (camera, sun, switches)
//   every lit pixel: rt_refl_lookup.frag (a ray query, a march against the kept depth, the hit's colour)
//   after the fog's composite (1a7482c0ec9991ea; or when the game leaves the scene's target, where there is no fog):
//     rt_refl_capture.comp  the lit colour and depth kept for the next frame's rays (the colour's levels: blits)
//   at the first dispatch after that (the exposure's): rt_refl_debug.comp, for RX_VK_RT_DEBUG's pictures only
//
// SWITCHES (read once; all need RX_VK_RT's bit 8):
//   RX_VK_RT_REFL_STRENGTH=<0-1>   the traced answer's share against the game's cube (1)
//   RX_VK_RT_REFL_ROUGH=<0-1>      the roughness past which a pixel keeps the game's cube and traces nothing (0.35); the traced
//                                  share fades out over the last 40 % below it. Measured at Lake Hylia, 4K: off 9.3 ms a frame,
//                                  0.6: 13.3, 0.35: 11.0, 0.2: 10.5, the water the same in all (it is far smoother); at 0.6 most
//                                  of the rough ground traced a ray for a change nobody can see (docs/ray-tracing.md)
//   RX_VK_RT_REFL_METAL_ROUGH=<0-1>  the same limit for a program whose environment BRDF takes its F0 from the material (armour,
//                                  water, but cloth too: where a rough reflection still weighs; the linker tells them from the fixed 0.04) (0.65: the
//                                  guard's plates still take the ground at 0.65, hardly at 0.5, not at 0.35; results/refl/mc_guard.png)
//   RX_VK_RT_REFL_METAL_RAYS=<1-16>  rays of such a pixel from roughness 0.2 on, spread over its cone (2; Kakariko, 4K: off 8.5 ms a
//                                  frame, the class off 9.4, 2 rays 9.8, 4 rays 11.1): one mirror ray on rough
//                                  armour drew hard blotches where hits met misses (Kakariko's guard, results/refl/m2_guard.png)
//   RX_VK_RT_REFL_LENGTH=<m>       how far a ray goes, world units = metres (300); its last fifth fades to the cube
//   RX_VK_RT_REFL_RAYS=<1-16>      rays a pixel (1: the reflection vector itself, the roughness a blur of the kept picture;
//                                  more: spread over the roughness's cone, their mean: noisy, for an upscaler's history)
//   RX_VK_RT_REFL_CONE=<x>         the cone's width for a roughness: the blur of a hit, the spread of more rays (1)
//   RX_VK_RT_REFL_STEPS=<0-256>    the march against the kept depth: steps a ray at most (16; 0: no march, the top level alone)
//   RX_VK_RT_REFL_MARCH_ALL=<0|1>  1: every ray marches; 0 (default): only a ray the top level has no answer for. Lake Hylia,
//                                  4K: off 8.7 ms a frame, every ray 24 steps 11.0, no march 10.1
//   RX_VK_RT_REFL_STRIDE=<texels>  that march's step on the kept picture (6)
//   RX_VK_RT_REFL_THICKNESS=<x>    how thick a surface of the kept depth is taken to be, as a share of its depth (0.03)
//   RX_VK_RT_REFL_DITHER=<0|1|2>   the dither of the march's start and of the cone's rays: 1 a pattern fixed to the pixel (the
//                                  default: steady frame to frame, with or without a temporal upscaler), 2 moved every frame
//                                  (for an upscaler's history to even out), 0 none
//   RX_VK_RT_REFL_SHARE=<0-3>      neighbours share their rays (2): 1 pairs side by side, 2 the 2 x 2 quad. One ray a pixel:
//                                  the quad's first pixel traces, the others on the same surface (vector and distance close)
//                                  take its answer: a quarter of the rays. Several (the material-F0 class's cone): each traces
//                                  its own and the quad's answers are averaged, a filter for the cone's grain. 0: every pixel
//                                  its own rays. A pixel takes the quad's answer only when its vector is within two pixels'
//                                  angle of the first pixel's (rippled water traces its own); 3: the quad with the wide test
//                                  it had (vectors within 18 degrees), which drew rippled water as 2 x 2 tiles, for comparison
//   RX_VK_RT_REFL_RES=<1-4>        the kept picture's size: the scene's over this (2: a quarter of the pixels to copy and
//                                  march over; the rippled water shows no difference against 1)
//   RX_VK_RT_REFL_MASK=<n>         the rays' instance mask (151: rt::kOpaque | rt::kCutout | rt::kSkinned | rt::kFoliage | rt::kCaster
//                                  (the world out of the camera's view, as the cascades draw it): fences, plant
//                                  cards, leaves and grass are cut by their alpha in the structure; the mesh-shader solids come
//                                  with kOpaque; 31: the cascades' casters too; never kLate, 32). Without opacity micromaps
//                                  (rt::scene_cuts() false) a cut card would be a whole opaque triangle: the cut classes
//                                  (kCutout, kFoliage, kCascade) are then taken out of whatever mask is set (151 -> 133)
//   RX_VK_RT_REFL_SUN=<x>, RX_VK_RT_REFL_AMBIENT=<x>   a hit off the kept picture is lit by the picture's mean light times
//                                  ambient + sun * 0.5 * visible (2, 0.5: a sunlit one about 1.5 of the mean, a shadowed one 0.5)
//   RX_VK_RT_REFL_CLAMP=<x>        the kept picture is held under this, scene units (64): a lamp's core in every blurred level
//   RX_VK_RT_DEBUG=refl|reflr|reflh|reflw|reflt|refln|reflv   a picture instead of the scene (shaders/rt_refl_debug.comp
//                                  names them: the traced term, roughness, hit kind, weight, distance, the normal, the
//                                  reflection vector). The lit programs then get a build of the lookup that stores what it
//                                  found (slower: not for timing)
//   RX_VK_RT_REFL_PROBE=<frames>   every that many frames, the game's light block and decode, logged
//   RX_VK_RT_REFL_CTL=<file>       a test's switches while the game runs: the file is read once a frame, its words are
//                                  off | on, view=<a debug picture's name, or none>, strength=, rough=, length=, rays=, cone=,
//                                  steps=, stride=, thickness=, mask=, dither=, sun=, ambient=, metal=, metalrays=, share=,
//                                  clock=<hour> (a test's: the world clock set once, as the Cheats page does; a map keeps
//                                  its hour until it is loaded again)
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

#include "rt_refl_spirv.h"
#include "vk_gprof.h"   // (RX_VK_PASS_TIMING: a span per pass, so the report names them)
#include "rt_toggle.h"   // (the Ray tracing: show row and its key)
#include "rt_views.h"    // (the Ray tracing: view row and its key)
#include "vk_menu.h"    // (menu_ask_cheat_action: the control file's clock=)
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_refl_capture_comp_spv.h"
#include "shaders/rt_refl_debug_comp_spv.h"
#include "shaders/rt_refl_lookup_frag_spv.h"
#include "shaders/rt_refl_lookup_basic_frag_spv.h"
#include "shaders/rt_refl_lookup_basic_views_frag_spv.h"
#include "shaders/rt_refl_lookup_views_frag_spv.h"
#include "vk_rt_hit.h"   // (the cut-outs' bits, where the device has no micromaps)
#include "vk_rt_cost.h"   // (ours: the finer timers of the draws' hook)
#include "vk_rt_refl_buf.h"   // (ours, not #727's: the reflection buffer way, RX_VK_RT_REFL_WAY=buffer)

#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt {
namespace {

constexpr uint64_t kFog = 0x1a7482c0ec9991eaull;   // (the fog's composite: the opaque scene is lit and hazed after its draws)
constexpr uint32_t kLightBlock = 0x4240;           // (the fragment stage's light block, by its size: docs/ray-tracing.md)
constexpr uint32_t kSceneBlock = 0x3500;           // (the scene's block, fragment uniform buffer 0: docs/ray-tracing.md)

float env_float(const char* name, float otherwise, float lo, float hi) {
    const char* e = getenv(name);
    return std::clamp(e && *e ? (float)atof(e) : otherwise, lo, hi);
}
int env_int(const char* name, int otherwise, int lo, int hi) {
    const char* e = getenv(name);
    return std::clamp(e && *e ? atoi(e) : otherwise, lo, hi);
}

struct Tune {
    float strength = env_float("RX_VK_RT_REFL_STRENGTH", 1.0f, 0.0f, 1.0f);
    float rough = env_float("RX_VK_RT_REFL_ROUGH", 0.35f, 0.01f, 1.0f);
    // (the material-F0 class's cutoff: its programs are armour and glass but cloth too (banners, bunting, tunics), which
    // traced at 0.65 with 2 rays for nothing visible: about 1.5 ms of the Market's 3.4. At Medium it is the others' cutoff;
    // the menu's High and Max widen it)
    float metal_rough = env_float("RX_VK_RT_REFL_METAL_ROUGH", 0.65f, 0.01f, 1.0f);
    int metal_rays = env_int("RX_VK_RT_REFL_METAL_RAYS", 2, 1, 16);
    float length = env_float("RX_VK_RT_REFL_LENGTH", 300.0f, 0.1f, 10000.0f);
    float cone = env_float("RX_VK_RT_REFL_CONE", 1.0f, 0.0f, 16.0f);
    float stride = env_float("RX_VK_RT_REFL_STRIDE", 6.0f, 1.0f, 256.0f);
    float thickness = env_float("RX_VK_RT_REFL_THICKNESS", 0.03f, 0.001f, 1.0f);
    float sun = env_float("RX_VK_RT_REFL_SUN", 2.0f, 0.0f, 64.0f);
    float ambient = env_float("RX_VK_RT_REFL_AMBIENT", 0.5f, 0.0f, 64.0f);
    float ceiling = env_float("RX_VK_RT_REFL_CLAMP", 64.0f, 0.01f, 65000.0f);
    int rays = env_int("RX_VK_RT_REFL_RAYS", 1, 1, 16);
    int steps = env_int("RX_VK_RT_REFL_STEPS", 16, 0, 256);
    int march_all = env_int("RX_VK_RT_REFL_MARCH_ALL", 0, 0, 1);
    int share = env_int("RX_VK_RT_REFL_SHARE", 2, 0, 3);
    int dither = env_int("RX_VK_RT_REFL_DITHER", 1, 0, 2);
    int res = env_int("RX_VK_RT_REFL_RES", 2, 1, 4);
    int mask = env_int("RX_VK_RT_REFL_MASK", (int)(kOpaque | kCutout | kSkinned | kFoliage | kCaster), 1, 255);
    int debug = 0;      // (rt_refl_lookup.frag's rf.flags.x: 0 none)
    bool off = false;   // (RX_VK_RT_REFL_CTL's off: every lookup is the game's)
    // (screen-space hits: a ray's colour taken from the frame before's picture where its hit was on screen, and the depth
    // march for what the structure lacks. Off: every hit is lit from the structure alone, so nothing that is only on the
    // screen (a fairy's glow, a particle, a lamp's halo) shows in a reflection, nor does a hit change as it leaves the screen;
    // the picture still gives the light level of a hit lit flat)
    int screen = env_int("RX_VK_RT_REFL_SCREEN", 0, 0, 1);
    // (a hit this near the ray's start fades to the game's lookup: metres, and more a metre of the pixel's distance. A
    // grazing ray over a floor meets the floor's own rims and seams within centimetres; lit flat in their material's mean they
    // drew streaks (the Temple of Time's inlays), which the frame before's picture had hidden by showing the floor itself)
    float close = env_float("RX_VK_RT_REFL_NEAR", 0.1f, 0.0f, 10.0f);
    float near_far = env_float("RX_VK_RT_REFL_NEAR_FAR", 0.004f, 0.0f, 1.0f);
    float glow = env_float("RX_VK_RT_REFL_GLOW", 1.0f, 0.0f, 1000.0f);   // (a hit's emission, the scene's, times this)
    // (a top level's hit lit flat is no brighter than this times the kept picture around its place: lit by the whole
    // picture's mean, a sun-facing pebble at a shaded water's edge came out white under a bright canopy; 0: no bound)
    float bound = env_float("RX_VK_RT_REFL_BOUND", 1.5f, 0.0f, 64.0f);
    // (a top level's hit on a material that lights itself (an emission record: a lantern's glass; or a tinted record: a
    // rupee's gem, which its program shades far brighter than its albedo lit flat) takes its colour from the kept picture
    // where it is on it at the depth it has, as the screen-space hits do, though they are off: so a lantern's reflection is
    // as bright as the lantern. Off it, or with this 0, such a hit is lit flat with its emission added)
    bool own = env_int("RX_VK_RT_REFL_OWN", 1, 0, 1) != 0;
    // (a gem's sphere map (the rupees' shine: a texture looked up by the view-space normal) traced instead: one mirror ray off
    // the facet, its light brought to the map's mean (rt_refl_sheen). The gain (0: the game's map), how much the map's colour
    // tints the traced light, and the traced answer's share against the map's texel)
    float sheen = env_float("RX_VK_RT_REFL_SHEEN", 1.0f, 0.0f, 16.0f);
    float sheen_tint = env_float("RX_VK_RT_REFL_SHEEN_TINT", 1.0f, 0.0f, 1.0f);
    float sheen_share = env_float("RX_VK_RT_REFL_SHEEN_SHARE", 1.0f, 0.0f, 1.0f);
    int sheen_bits = env_int("RX_VK_RT_REFL_SHEEN_BITS", 0, 0, 7);   // (a test's: 1, 2 the normal's x, y turned over; 4 the facet's normal)
    static int view_of(const char* name) {
        static const char* const names[] = {"refl", "reflr", "reflh", "reflw", "reflt", "refln", "reflv"};
        for (int i = 0; i < 7; i++)
            if (!strcmp(name, names[i])) return i + 1;
        return 0;
    }
    Tune() { debug = view_of(debug_view()); }
};
Tune& tune_now() {
    static Tune t;
    return t;
}
const Tune& tune() { return tune_now(); }
bool refl_on() { return (mode() & kRefl) != 0; }
/// The game's own picture: the control file's off, or the Ray tracing: show row (rt_toggle.h)
bool off() { return tune().off || hidden(mode(), opts.rt_shown); }

/// The rays' instance mask: without opacity micromaps the cut classes would hit as whole triangles, so they go
uint32_t ray_mask(int mask) {
    if (scene_cuts() || scene_alpha()) return (uint32_t)mask;
    const uint32_t m = (uint32_t)mask & ~(uint32_t)(kCutout | kFoliage | kCascade);
    return m ? m : (uint32_t)(kOpaque | kSkinned);
}

/// The Graphics tab's Reflections: max roughness row (vk_menu.h opts.rt_refl_rough), once a frame: a change sets the
/// roughness limits of ordinary surfaces and of the material-F0 class (metal, glass); RX_VK_RT_REFL_ROUGH holds them instead
void apply_menu() {
    static const bool env = env_float("RX_VK_RT_REFL_ROUGH", -1.0f, -1.0f, 1.0f) >= 0.0f || env_float("RX_VK_RT_REFL_METAL_ROUGH", -1.0f, -1.0f, 1.0f) >= 0.0f;
    static int applied = -1;
    const int step = std::clamp(opts.rt_refl_rough, 0, 3);
    if (env || step == applied) return;
    static const float rough[4] = {0.2f, 0.35f, 0.5f, 1.0f}, metal[4] = {0.2f, 0.65f, 0.65f, 1.0f};
    Tune& t = tune_now();
    t.rough = rough[step], t.metal_rough = metal[step];
    if (applied >= 0) logf("vk: rt refl: max roughness %d (%.2f, metal and glass %.2f)", step, t.rough, t.metal_rough);
    applied = step;
}

/// RX_VK_RT_REFL_CTL=<file>: the file's words over the switches, once a frame (a test's: nothing is read without it)
void read_ctl() {
    static const char* const path = getenv("RX_VK_RT_REFL_CTL");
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
        const auto value = [&](const char* name) -> const char* {
            const size_t l = strlen(name);
            return !strncmp(w, name, l) && w[l] == '=' ? w + l + 1 : nullptr;
        };
        const char* v;
        if (!strcmp(w, "off")) t.off = true;
        else if (!strcmp(w, "on")) t.off = false;
        else if ((v = value("view"))) t.debug = Tune::view_of(v);
        else if ((v = value("strength"))) t.strength = std::clamp((float)atof(v), 0.0f, 1.0f);
        else if ((v = value("rough"))) t.rough = std::clamp((float)atof(v), 0.01f, 1.0f);
        else if ((v = value("metal"))) t.metal_rough = std::clamp((float)atof(v), 0.01f, 1.0f);
        else if ((v = value("metalrays"))) t.metal_rays = std::clamp(atoi(v), 1, 16);
        else if ((v = value("length"))) t.length = std::clamp((float)atof(v), 0.1f, 10000.0f);
        else if ((v = value("cone"))) t.cone = std::clamp((float)atof(v), 0.0f, 16.0f);
        else if ((v = value("stride"))) t.stride = std::clamp((float)atof(v), 1.0f, 256.0f);
        else if ((v = value("thickness"))) t.thickness = std::clamp((float)atof(v), 0.001f, 1.0f);
        else if ((v = value("sun"))) t.sun = std::clamp((float)atof(v), 0.0f, 64.0f);
        else if ((v = value("ambient"))) t.ambient = std::clamp((float)atof(v), 0.0f, 64.0f);
        else if ((v = value("rays"))) t.rays = std::clamp(atoi(v), 1, 16);
        else if ((v = value("steps"))) t.steps = std::clamp(atoi(v), 0, 256);
        else if ((v = value("marchall"))) t.march_all = std::clamp(atoi(v), 0, 1);
        else if ((v = value("share"))) t.share = std::clamp(atoi(v), 0, 3);
        else if ((v = value("screen"))) t.screen = atoi(v) != 0;
        else if ((v = value("near"))) t.close = std::clamp((float)atof(v), 0.0f, 10.0f);
        else if ((v = value("nearfar"))) t.near_far = std::clamp((float)atof(v), 0.0f, 1.0f);
        else if ((v = value("glow"))) t.glow = std::clamp((float)atof(v), 0.0f, 1000.0f);
        else if ((v = value("own"))) t.own = atoi(v) != 0;
        else if ((v = value("sheen"))) t.sheen = std::clamp((float)atof(v), 0.0f, 16.0f);
        else if ((v = value("sheentint"))) t.sheen_tint = std::clamp((float)atof(v), 0.0f, 1.0f);
        else if ((v = value("sheenshare"))) t.sheen_share = std::clamp((float)atof(v), 0.0f, 1.0f);
        else if ((v = value("sheenbits"))) t.sheen_bits = std::clamp(atoi(v), 0, 7);
        else if ((v = value("bound"))) t.bound = std::clamp((float)atof(v), 0.0f, 64.0f), logf("vk: rt refl: flat hits bound at %.2f", t.bound);
        else if ((v = value("clock"))) {   // (a test's: the world clock set to that hour once, as the Cheats page does)
            static int asked = -1;
            const int hour = std::clamp(atoi(v), 0, 23);
            if (hour != asked) asked = hour, menu_ask_cheat_action(100 + hour), logf("vk: rt refl: the world clock asked to %02d:00", hour);
        }
        else if ((v = value("dither"))) t.dither = std::clamp(atoi(v), 0, 2);
        else if ((v = value("mask"))) t.mask = std::clamp(atoi(v), 1, 255);
    }
    logf("vk: rt refl: switches now: %s, share %d, view %d, strength %.2f, rough %.2f, metal %.2f / %d rays, length %.0f, rays %d, "
         "cone %.2f, steps %d, stride %.0f, thickness %.3f, mask %d, dither %d, sun %.2f, ambient %.2f, sheen %.2f / bits %d",
         t.off ? "off" : "on", t.share, t.debug, t.strength, t.rough, t.metal_rough, t.metal_rays, t.length, t.rays, t.cone, t.steps,
         t.stride, t.thickness, t.mask, t.dither, t.sun, t.ambient, t.sheen, t.sheen_bits);
}

/// rt_refl_lookup.frag's frame block (std140; the matrices row major, as rt::View has them)
struct FrameBlock {
    float inv_view_proj[16], prev_view_proj[16];
    float eye[4], size[4], sun[4], sun_light[4], ambient[4], decode[4], tune[4], march[4];
    int32_t flags[4], count[4];
    float close[4];
    float sheen[4];   // (rt_refl_sheen: the gain, the map's tint, the traced share)
};
// (a slot a frame, in turn: a frame's is read after later ones are written. Slot 0 stays zero: "off", for every draw that is
// not into the scene's colour)
constexpr uint32_t kBlockSlots = 17, kBlockStride = 512, kSets = 16;
struct Light {
    bool known = false;
    float decode[2]{}, sun[3]{}, ambient[3]{};
};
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
};

struct State {
    std::mutex mu;
    // made once
    bool tried = false, ready = false;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;   // (the lit programs' set of ours: rt_refl_spirv::kBindings bindings)
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set_none = VK_NULL_HANDLE, sets[kSets]{};
    VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;
    Pipe capture, debug;
    VkBuffer block = VK_NULL_HANDLE;
    VmaAllocation block_memory = nullptr;
    uint8_t* block_at = nullptr;
    uint32_t block_slot = 0;
    Image none_color, none_depth;       // (1 x 1: what the set holds while there is no kept picture)
    // the scene's size
    uint32_t width = 0, height = 0;     // (the scene's; the kept picture's is that over RX_VK_RT_REFL_RES)
    Image color, depth, found;          // (the kept colour and depth; the debug pictures' image, the scene's size, made when asked for)
    std::vector<std::pair<Image, uint64_t>> dead;   // (images of another size, and the frame they were let go at)
    // views of the game's textures (the scene's depth and colour), dropped when a texture goes
    std::map<std::tuple<VkImage, uint32_t, uint32_t, uint32_t>, VkImageView> views;
    std::vector<std::pair<VkImageView, uint64_t>> dead_views;
    uint64_t views_gen = 0;
    // the set a scene's draws bind: written again (the next of the ring) when what it names has changed
    uint32_t set_turn = 0;
    VkDescriptorSet set_scene = VK_NULL_HANDLE;
    struct Named {
        VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
        VkImageView color = VK_NULL_HANDLE, depth = VK_NULL_HANDLE, found = VK_NULL_HANDLE;
        VkBuffer materials = VK_NULL_HANDLE, alpha_table = VK_NULL_HANDLE, alpha_bits = VK_NULL_HANDLE;
        bool operator==(const Named&) const = default;
    } named;
    // the frame
    uint64_t frame = ~0ull;
    bool asked = false, prepared = false, captured = false, lit_started = false, fog_seen = false, fog_before = false, shown = false;
    uint32_t block_offset = 0;          // (this frame's slot of the block, for the set's dynamic offset)
    Texture* scene = nullptr;           // (the scene's colour target: where the frame before's lit draws went)
    uint32_t scene_id = 0;
    Texture* lit = nullptr;             // (this frame's lit draws' target and its depth, for the capture)
    Texture* lit_depth = nullptr;
    uint32_t lit_level = 0, lit_layer = 0, lit_depth_level = 0, lit_depth_layer = 0;
    uint64_t lit_gen = 0;
    reflbuf::Frame fast_fr;   // (ours: the buffer way's frame as the last locked draw built it, for the draws after the capture: refl_before_draw's lock-free path)
    uint64_t fast_frame = 0;
    struct Vote { Texture* tex; uint32_t id; int draws; } votes[4]{};
    Light light;                        // (what the game lights the area with, as last read from a lit draw's blocks)
    // the kept picture's camera
    uint64_t kept_frame = 0;            // (the frame the picture was kept at; 0: none)
    float kept_view_proj[16]{};
    // the log
    std::atomic<int64_t> patched{0}, modules{0};
    int told = 0;
    const char* capture_why = "-";   // (why the last capture / debug picture was not made, for the status line)
    const char* show_why = "-";
    uint32_t lit_draws = 0, bound = 0;
};
State& st() {
    static State& s = *new State;
    return s;
}

/// The build that tests the cut-outs' bits in its rays (no micromaps: rt::scene_alpha()), with the hit's triangle where the device gives it
rt_refl_spirv::Lookup alpha_lookup(bool views) {
    size_t words = 0;
    const uint32_t* code = hit::refl_lookup(views, scene_position_fetch(), &words);
    return rt_refl_spirv::Lookup(code, words, views);
}

const rt_refl_spirv::Lookup& lookup() {
    // (with a debug picture asked for at the start, the build that stores them, under early fragment tests; the pictures
    // cannot be switched on later by RX_VK_RT_REFL_CTL in a run started without one)
    static const bool views = Tune::view_of(debug_view()) != 0 || views_switch();   // (RX_VK_RT_VIEWS=1: linked, shown only by the Ray tracing: view row, rt_views.h)
    // (and the build with the opacity micromap and position fetch extensions only on a device where the scene has both)
    static const bool full = scene_cuts() && scene_position_fetch();
#define RT_REFL_BUILD(name, early) rt_refl_spirv::Lookup(name, sizeof name / 4, early)
    static const rt_refl_spirv::Lookup lk = scene_alpha() ? alpha_lookup(views) : views ? (full ? RT_REFL_BUILD(RT_REFL_LOOKUP_VIEWS_FRAG_SPV, true) : RT_REFL_BUILD(RT_REFL_LOOKUP_BASIC_VIEWS_FRAG_SPV, true))
                                                  : (full ? RT_REFL_BUILD(RT_REFL_LOOKUP_FRAG_SPV, false) : RT_REFL_BUILD(RT_REFL_LOOKUP_BASIC_FRAG_SPV, false));
#undef RT_REFL_BUILD
    return lk;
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

/// An image of ours: in the general layout from the start (as every image of the replay), and black
bool make_image(VkCommandBuffer cmd, Image& im, VkFormat format, uint32_t width, uint32_t height, uint32_t levels) {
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
    const VkClearColorValue black{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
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

bool make_pipe(Pipe& p, const uint32_t* code, size_t bytes, const std::vector<VkDescriptorType>& bindings, uint32_t push) {
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (size_t i = 0; i < bindings.size(); i++) b.push_back({(uint32_t)i, bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = (uint32_t)b.size(), li.pBindings = b.data();
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set;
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

/// The lit programs' set of ours (k.mu held): made on its own, as a program's layout may be made before any draw. Its
/// bindings are rt_refl_lookup.frag's
bool make_set_layout(State& k) {
    if (k.set_layout) return true;
    const VkShaderStageFlags f = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding b[rt_refl_spirv::kBindings] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, f, nullptr},     {1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, f, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, f, nullptr},     {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, f, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr},             {5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, f, nullptr},
        {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr},             {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = rt_refl_spirv::kBindings, li.pBindings = b;
    return vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &k.set_layout) == VK_SUCCESS;
}

/// A set's six bindings written. A null top level or materials buffer is the device's null descriptor (a ray then meets
/// nothing, a record reads zero): make_once refuses a device without it
void write_set(State& k, VkDescriptorSet set, const State::Named& n) {
    const VkDescriptorBufferInfo block{k.block, 0, sizeof(FrameBlock)};
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as.accelerationStructureCount = 1, as.pAccelerationStructures = &n.tlas;
    const VkDescriptorImageInfo color{k.linear, n.color, VK_IMAGE_LAYOUT_GENERAL}, depth{k.nearest, n.depth, VK_IMAGE_LAYOUT_GENERAL},
        found{VK_NULL_HANDLE, n.found, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo materials{n.materials, 0, VK_WHOLE_SIZE}, alpha_table{n.alpha_table, 0, VK_WHOLE_SIZE},
                                 alpha_bits{n.alpha_bits, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[rt_refl_spirv::kBindings]{};
    const VkDescriptorType types[rt_refl_spirv::kBindings] = {
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    for (uint32_t i = 0; i < rt_refl_spirv::kBindings; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstSet = set, w[i].dstBinding = i, w[i].descriptorCount = 1;
        w[i].descriptorType = types[i];
    }
    w[0].pBufferInfo = &block, w[1].pNext = &as, w[2].pImageInfo = &color, w[3].pImageInfo = &depth, w[4].pBufferInfo = &materials;
    w[5].pImageInfo = &found, w[6].pBufferInfo = &alpha_table, w[7].pBufferInfo = &alpha_bits;
    vkUpdateDescriptorSets(dev.device, rt_refl_spirv::kBindings, w, 0, nullptr);
}

/// Everything that does not depend on the scene's size (k.mu held; outside a pass: the 1 x 1 images are cleared here)
bool make_once(VkCommandBuffer cmd, State& k) {
    if (k.tried) return k.ready;
    k.tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return logf("vk: rt refl: no push descriptors: off"), false;
    if (!dev.null_descriptor) return logf("vk: rt refl: no null descriptors on this device: off"), false;
    if (!make_set_layout(k)) return false;
    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(dev.device, &sc, nullptr, &k.nearest) != VK_SUCCESS) return false;
    sc.magFilter = sc.minFilter = VK_FILTER_LINEAR, sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    if (vkCreateSampler(dev.device, &sc, nullptr, &k.linear) != VK_SUCCESS) return false;
    const uint32_t sets = kSets + 1;
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, sets},
                                          {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, sets},
                                          {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * sets},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * sets},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets}};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets = sets, pc.poolSizeCount = 5, pc.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev.device, &pc, nullptr, &k.pool) != VK_SUCCESS) return false;
    VkDescriptorSetLayout layouts[kSets + 1];
    VkDescriptorSet made[kSets + 1]{};
    for (VkDescriptorSetLayout& l : layouts) l = k.set_layout;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = k.pool, ai.descriptorSetCount = sets, ai.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(dev.device, &ai, made) != VK_SUCCESS) return false;
    k.set_none = made[kSets];
    for (uint32_t i = 0; i < kSets; i++) k.sets[i] = made[i];
    void* at = nullptr;
    if (!create_buffer((uint64_t)kBlockSlots * kBlockStride, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, k.block, k.block_memory, &at) || !at)
        return false;
    k.block_at = (uint8_t*)at;
    std::memset(k.block_at, 0, (size_t)kBlockSlots * kBlockStride);
    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    if (!make_pipe(k.capture, RT_REFL_CAPTURE_COMP_SPV, sizeof RT_REFL_CAPTURE_COMP_SPV, {S, S, I, I}, 24) ||
        !make_pipe(k.debug, RT_REFL_DEBUG_COMP_SPV, sizeof RT_REFL_DEBUG_COMP_SPV, {S, I}, 16))
        return logf("vk: rt refl: a pipeline was not made: off"), false;
    if (!make_image(cmd, k.none_color, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1) || !make_image(cmd, k.none_depth, VK_FORMAT_R32_SFLOAT, 1, 1, 1))
        return false;
    State::Named none;
    none.color = none.found = k.none_color.view, none.depth = k.none_depth.view;
    write_set(k, k.set_none, none);
    const Tune& t = tune();
    logf("vk: rt refl: on: a ray a lit pixel under roughness %.2f, %.0f m, strength %.2f, %d ray%s, march %d steps of %.0f texels, the "
         "kept picture at 1/%d, mask %d%s; the lookup is in %lld fragment modules (of %lld read from the program cache)",
         t.rough, t.length, t.strength, t.rays, t.rays == 1 ? "" : "s", t.steps, t.stride, t.res, (int)ray_mask(t.mask), t.debug ? ", a debug picture" : "",
         (long long)k.patched.load(), (long long)k.modules.load());
    return k.ready = true;
}

/// The images of the scene's size (k.mu held; outside a pass)
bool make_sized(VkCommandBuffer cmd, State& k, uint32_t width, uint32_t height) {
    const bool want_found = tune().debug != 0;
    if (k.width == width && k.height == height && k.color.image && (k.found.image || !want_found)) return true;
    if (k.width != width || k.height != height) {
        for (Image* im : {&k.color, &k.depth, &k.found}) let_go(k, *im);
        k.width = k.height = 0, k.kept_frame = 0;
        const uint32_t cw = (width + (uint32_t)tune().res - 1) / (uint32_t)tune().res, ch = (height + (uint32_t)tune().res - 1) / (uint32_t)tune().res;
        uint32_t levels = 1;
        while (levels < 9 && (std::min(cw, ch) >> levels) > 0) levels++;
        if (!make_image(cmd, k.color, VK_FORMAT_R16G16B16A16_SFLOAT, cw, ch, levels) || !make_image(cmd, k.depth, VK_FORMAT_R32_SFLOAT, cw, ch, 1))
            return logf("vk: rt refl: its images were not made (%ux%u)", width, height), false;
        k.width = width, k.height = height;
        logf("vk: rt refl: images for a scene of %ux%u (the kept picture %ux%u, %u levels)", width, height, cw, ch, levels);
    }
    if (want_found && !k.found.image && !make_image(cmd, k.found, VK_FORMAT_R16G16B16A16_SFLOAT, width, height, 1)) return false;
    return true;
}

struct Writes {
    VkWriteDescriptorSet w[8]{};
    VkDescriptorImageInfo image[8]{};
    uint32_t n = 0;
    VkWriteDescriptorSet& next(VkDescriptorType type) {
        VkWriteDescriptorSet& x = w[n];
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstBinding = n, x.descriptorCount = 1, x.descriptorType = type;
        return n++, x;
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
    void run(VkCommandBuffer cmd, const Pipe& p, uint32_t width, uint32_t height, const void* push, uint32_t push_size) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, n, w);
        vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
        vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    }
};

/// What the game lights the scene with, from the draw's own uniform blocks: the cube's decode (the scene block's words 256,
/// 257), the hemisphere ambient's two colours (the light block's words 292.., 296..) and the sun's colour (its words 20..22; 16..18 are its direction).
/// For the hits the kept picture does not show. false: this draw has not both blocks (l is then left as it was: the
/// values are an area's, the same for every draw of it)
bool read_light(const NvnState& s, const Program& p, Light& l) {
    const nvn_p_bind_buf& scene = s.ubo[1][0];
    float decode[2]{};
    if (!scene.addr || scene.size != kSceneBlock || !memory_read_as_submitted(scene.addr + 0x400, decode, sizeof decode)) return false;
    if (!std::isfinite(decode[0]) || !std::isfinite(decode[1]) || decode[0] <= 0.0f || decode[0] > 1e6f) return false;
    for (int i = 0; i < 16; i++) {
        const nvn_p_bind_buf& b = s.ubo[1][i];
        if (!b.addr || b.size != kLightBlock) continue;
        float f[300]{};
        if (!memory_read_as_submitted(b.addr, f, sizeof f)) return false;
        l.decode[0] = decode[0], l.decode[1] = decode[1], l.known = true;
        for (int c = 0; c < 3; c++) {
            const float sun = f[20 + c], sky = f[292 + c], ground = f[296 + c];
            l.sun[c] = std::isfinite(sun) ? std::clamp(sun, 0.0f, 1000.0f) : 0.0f;
            l.ambient[c] = std::isfinite(sky) && std::isfinite(ground) ? std::clamp(0.5f * (sky + ground), 0.0f, 1000.0f) : 0.0f;
        }
        static const int every = env_int("RX_VK_RT_REFL_PROBE", 0, 0, 100000);
        if (every && texture_frame_no() % (uint64_t)every == 0) {
            std::string line;
            char t[48];
            const auto words = [&](uint32_t from, uint32_t count) {
                snprintf(t, sizeof t, " [%u]", from), line += t;
                for (uint32_t w = 0; w < count; w++) snprintf(t, sizeof t, " %.4g", f[from + w]), line += t;
            };
            words(0, 32), words(84, 16), words(216, 12), words(240, 8), words(272, 4), words(288, 12);
            logf("vk: rt refl: probe frame %llu, program %016llx, light block in fragment buffer %d:%s; decode s %.5g k %.5g",
                 (unsigned long long)texture_frame_no(), (unsigned long long)p.key, i, line.c_str(), l.decode[0], l.decode[1]);
        }
        return true;
    }
    return false;
}

bool scene_sized(const DrawTargets& at) {
    const View& v = view();
    return at.n && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && v.valid &&
           v.frame == texture_frame_no() && at.width == v.width && at.height == v.height;
}

/// This frame's set and block (k.mu held), before the first lit draw into the scene. 1: made; 0: none this frame (the lit
/// programs then bind the "off" set, and the picture is the game's own); -1: not from this draw, a later one may do
int prepare(VkCommandBuffer cmd, State& k, const NvnState& s, const Program& p) {
    const View& v = view();
    const uint64_t now = texture_frame_no();
    if (!v.valid || v.frame != now || v.width < 64 || v.height < 64) return 0;
    read_light(s, p, k.light);
    if (!k.light.known) return -1;   // (no lit draw has shown the game's decode yet)
    const Light& light = k.light;
    struct Disturbed {   // (from here commands are recorded: the game's programs push their descriptors again after)
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    if (!make_once(cmd, k) || !make_sized(cmd, k, v.width, v.height)) return 0;
    // (the top level: its builds are recorded here; it ends with a full barrier)
    State::Named n;
    n.tlas = scene_tlas(cmd);
    if (!n.tlas) return 0;
    const Tune& t = tune();
    const bool kept = k.kept_frame && now - k.kept_frame <= 2;
    n.color = k.color.view, n.depth = k.depth.view, n.materials = scene_materials();
    n.alpha_table = hit::table(), n.alpha_bits = hit::bits();   // (the cut-outs' bits, with scene_alpha(); null otherwise)
    n.found = t.debug && k.found.image ? k.found.view : k.none_color.view;
    if (!(n == k.named) || !k.set_scene) {
        k.set_turn = (k.set_turn + 1) % kSets;
        k.set_scene = k.sets[k.set_turn], k.named = n;
        write_set(k, k.set_scene, n);
    }
    if (t.debug && k.found.image) {   // (the debug pictures' image: where no lit program draws this frame, nothing)
        const VkClearColorValue none{};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, k.found.image, VK_IMAGE_LAYOUT_GENERAL, &none, 1, &all);
        full_barrier(cmd, "barrier (rt refl: the debug image cleared)");
    }
    FrameBlock fb{};
    std::memcpy(fb.inv_view_proj, v.inv_view_proj, sizeof fb.inv_view_proj);
    std::memcpy(fb.prev_view_proj, kept ? k.kept_view_proj : v.view_proj, sizeof fb.prev_view_proj);
    for (int i = 0; i < 3; i++) {
        fb.eye[i] = v.eye[i], fb.sun[i] = v.sun[i];
        fb.sun_light[i] = t.sun, fb.ambient[i] = t.ambient;
    }
    fb.eye[3] = 1.0f;
    fb.size[0] = (float)v.width, fb.size[1] = (float)v.height, fb.size[2] = 1.0f / (float)v.width, fb.size[3] = 1.0f / (float)v.height;
    fb.sun[3] = v.sun_known && v.sun_shadows ? 1.0f : 0.0f;
    fb.sun_light[3] = !kept ? 0.0f : t.screen ? 2.0f : 1.0f;   // (the kept picture: 1 its light level only, 2 its colours too)
    fb.ambient[3] = t.own ? 1.0f : 0.0f;
    fb.decode[0] = light.decode[0], fb.decode[1] = light.decode[1], fb.decode[2] = t.metal_rough, fb.decode[3] = 0.2f;
    fb.tune[0] = t.strength, fb.tune[1] = t.rough, fb.tune[2] = t.length, fb.tune[3] = t.cone;
    // (a world unit across the view at depth 1, in texels of the kept picture: the projection's [1][1] is 1 / tan(half fov))
    fb.march[0] = t.screen ? (float)t.steps : 0.0f, fb.march[1] = t.thickness, fb.march[2] = t.stride, fb.march[3] = std::fabs(v.proj[5]) * 0.5f * (float)k.color.height;
    fb.flags[0] = t.debug, fb.flags[1] = ray_mask(t.mask), fb.flags[2] = (int32_t)(now & 0xffff), fb.flags[3] = t.dither;
    fb.close[0] = t.close, fb.close[1] = t.near_far, fb.close[2] = t.glow, fb.close[3] = t.bound;
    fb.count[0] = t.rays, fb.count[1] = t.metal_rays, fb.count[2] = t.march_all, fb.count[3] = t.share;
    fb.sheen[0] = t.sheen, fb.sheen[1] = t.sheen_tint, fb.sheen[2] = t.sheen_share, fb.sheen[3] = (float)t.sheen_bits;
    k.block_slot = k.block_slot % (kBlockSlots - 1) + 1;   // (1 .. kBlockSlots - 1: slot 0 is "off")
    k.block_offset = k.block_slot * kBlockStride;
    std::memcpy(k.block_at + k.block_offset, &fb, sizeof fb);
    if (k.told < 3) {
        k.told++;
        logf("vk: rt refl: frame %llu: %ux%u, decode s %.4g k %.4g, sun %.3f %.3f %.3f (%s), ambient %.3f %.3f %.3f%s",
             (unsigned long long)now, v.width, v.height, light.decode[0], light.decode[1], fb.sun_light[0], fb.sun_light[1], fb.sun_light[2],
             fb.sun[3] != 0.0f ? "shadowed by a ray" : "not in this scene", fb.ambient[0], fb.ambient[1], fb.ambient[2],
             kept ? "" : " (no kept picture yet: hits are lit flat)");
    }
    return 1;
}

/// The lit scene kept for the next frame's rays (k.mu held): its colour with blurrier levels, its depth as a distance
void capture(VkCommandBuffer cmd, State& k) {
    k.captured = true;
    if (off()) return (void)(k.capture_why = "switched off");   // (no lit draw traces: nothing will read it)
    const View& v = view();
    Texture* color = k.lit;
    Texture* depth = k.lit_depth && k.lit_depth->image && is_depth_format(k.lit_depth->format) ? k.lit_depth : v.depth;
    uint32_t depth_level = depth == k.lit_depth ? k.lit_depth_level : 0, depth_layer = depth == k.lit_depth ? k.lit_depth_layer : 0;
    if (!k.ready || !k.color.image || !color || !color->image || !depth || !depth->image || k.lit_gen != texture_destroy_generation()) return (void)(k.capture_why = "check 1");
    if (color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !is_depth_format(depth->format)) return (void)(k.capture_why = "check 2");
    if (std::max(1u, color->width >> k.lit_level) != k.width || std::max(1u, color->height >> k.lit_level) != k.height) return (void)(k.capture_why = "check 3");
    if (std::max(1u, depth->width >> depth_level) != k.width || std::max(1u, depth->height >> depth_level) != k.height) {
        depth = v.depth, depth_level = depth_layer = 0;   // (a depth of another size: the pre-pass's)
        if (!depth || !depth->image || !is_depth_format(depth->format) || depth->width != k.width || depth->height != k.height) return (void)(k.capture_why = "check 4");
    }
    if (!(color->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(depth->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return (void)(k.capture_why = "check 5");
    if (!v.valid || v.frame != texture_frame_no()) return (void)(k.capture_why = "check 6");
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, k.lit_level, k.lit_layer);
    const VkImageView scene_depth = game_view(k, depth, VK_IMAGE_ASPECT_DEPTH_BIT, depth_level, depth_layer);
    if (!scene || !scene_depth) return (void)(k.capture_why = "check 7");
    const uint32_t cw = k.color.width, ch = k.color.height;
    full_barrier(cmd, "barrier (rt refl: before the picture is kept)");   // (the lit draws, the fog)
    {
        GprofSpan timed(cmd, "rt refl: the lit picture kept");
        Writes w;
        w.sampled(k.nearest, scene);
        w.sampled(k.nearest, scene_depth);
        w.stored(k.color.level0);
        w.stored(k.depth.view);
        const struct { int32_t size[2]; int32_t scale; float ceiling; float depth_k[2]; } pc{
            {(int32_t)cw, (int32_t)ch}, tune().res, tune().ceiling, {v.proj[10], v.proj[11]}};
        w.run(cmd, k.capture, cw, ch, &pc, sizeof pc);
        for (uint32_t l = 1; l < k.color.levels; l++) {   // (its levels: each a blit of the one below)
            full_barrier(cmd, "barrier (rt refl: the kept picture's levels)");
            VkImageBlit b{};
            b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 1};
            b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
            b.srcOffsets[1] = {(int32_t)std::max(1u, cw >> (l - 1)), (int32_t)std::max(1u, ch >> (l - 1)), 1};
            b.dstOffsets[1] = {(int32_t)std::max(1u, cw >> l), (int32_t)std::max(1u, ch >> l), 1};
            vkCmdBlitImage(cmd, k.color.image, VK_IMAGE_LAYOUT_GENERAL, k.color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
        }
    }
    full_barrier(cmd, "barrier (rt refl: the picture kept)");
    k.kept_frame = texture_frame_no(), k.capture_why = "kept";
    std::memcpy(k.kept_view_proj, v.view_proj, sizeof k.kept_view_proj);
}

/// RX_VK_RT_DEBUG's picture over the scene's colour (k.mu held): what each lit pixel stored of its lookup this frame
/// (ours, not #727's) The buffer way's debug view (view=reflection | reflhit): the reflection buffer over the lit target, at the same moment the old way's picture goes (the first target an eighth of the scene's width after the picture
/// was kept: everything is in the scene's colour by then, the water too, and the tone map has not read it)
void show_buffer(VkCommandBuffer cmd, State& k) {
    k.shown = true;
    Texture* color = k.lit;
    if (!k.prepared || !color || !color->image || k.lit_gen != texture_destroy_generation()) return (void)(k.show_why = "buffer view: check 1");
    if (color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT)) return (void)(k.show_why = "buffer view: check 2");
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, k.lit_level, k.lit_layer);
    if (!scene) return (void)(k.show_why = "buffer view: check 4");
    full_barrier(cmd, "barrier (rt refl: before the buffer's view)");
    if (reflbuf::sampling_now()) reflbuf::measure_weight(cmd, scene, k.width, k.height);   // (a sampled frame: the picture against the buffer's radiance, before a view writes over it)
    full_barrier(cmd, "barrier (rt refl: the weight's measure, before the view)");
    const bool drew = reflbuf::view_mode() ? reflbuf::show_view(cmd, scene, k.width, k.height) : false;
    if (drew) texture_written(color);
    k.show_why = drew ? "buffer view shown" : "buffer view: the buffer way has nothing to show";
    full_barrier(cmd, "barrier (rt refl: the buffer's view)");
}

void show(VkCommandBuffer cmd, State& k) {
    k.shown = true;
    Texture* color = k.lit;
    if (!k.prepared || !k.found.image || !color || !color->image || k.lit_gen != texture_destroy_generation()) return (void)(k.show_why = "check 1");
    if (color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT)) return (void)(k.show_why = "check 2");
    if (std::max(1u, color->width >> k.lit_level) != k.width || std::max(1u, color->height >> k.lit_level) != k.height) return (void)(k.show_why = "check 3");
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    end_pass(cmd);
    const VkImageView scene = game_view(k, color, VK_IMAGE_ASPECT_COLOR_BIT, k.lit_level, k.lit_layer);
    if (!scene) return (void)(k.show_why = "check 4");
    full_barrier(cmd, "barrier (rt refl: before the debug picture)");
    Writes w;
    w.sampled(k.nearest, k.found.view);
    w.stored(scene);
    const int view = tune().debug;
    // (the roughness and the shares are 0..1: shown at a middle exposure's white; the radiance as it is)
    const struct { int32_t size[2]; float gain, dim; } pc{{(int32_t)k.width, (int32_t)k.height}, view == 1 ? 1.0f : 0.5f, view == 1 ? 0.0f : 0.15f};
    w.run(cmd, k.debug, k.width, k.height, &pc, sizeof pc);
    texture_written(color), k.show_why = "shown";
    full_barrier(cmd, "barrier (rt refl: the debug picture)");
}

/// (k.mu held) a new frame: last frame's votes say which target is the scene's colour
void new_frame(State& k, uint64_t now) {
    k.frame = now;
    State::Vote best{};
    for (const State::Vote& v : k.votes)
        if (v.draws > best.draws) best = v;
    if (best.tex) k.scene = best.tex, k.scene_id = best.id;
    for (State::Vote& v : k.votes) v = {};
    if (now % 600 == 0)
        logf("vk: rt refl: status: prepared %d, %u lit draws into the scene (%u with the frame's set), fog %d, kept: %s, debug picture: %s, "
             "linked %lld of %lld modules", (int)k.prepared, k.lit_draws, k.bound, (int)k.fog_seen, k.capture_why, k.show_why,
             (long long)k.patched.load(), (long long)k.modules.load());
    k.lit_draws = k.bound = 0;
    k.fog_before = k.fog_seen;
    k.asked = k.prepared = k.captured = k.lit_started = k.fog_seen = k.shown = false;
    k.lit = k.lit_depth = nullptr;
    free_dead(k);
    apply_menu();
    read_ctl();
    if (const char* v = view_name(kViewPartRefl)) tune_now().debug = Tune::view_of(v);   // (the Ray tracing: view row, rt_views.h)
}

} // namespace

// ---- the way in: the lit programs' fragment modules, their set, and what is bound there --------------------------------

uint32_t refl_patch_fragment(std::vector<uint32_t>& spirv, bool after_gi) {
    if (!refl_on() || !scene_supported()) return 0;
    if (reflbuf::wanted()) return reflbuf::patch_fragment(spirv, after_gi);   // (ours, not #727's: the buffer way's lookup, linked by this linker)
    // (the lookup's pixels share rays through quad swaps: a device without them in fragment shaders gets no reflections)
    static const bool quads = [] {
        VkPhysicalDeviceSubgroupProperties sp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &sp;
        vkGetPhysicalDeviceProperties2(dev.physical, &p2);
        const bool ok = (sp.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT) && (sp.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT);
        if (!ok) logf("vk: rt refl: the device has no quad subgroup operations in fragment shaders: off");
        return ok;
    }();
    if (!quads) return 0;
    State& k = st();
    k.modules++;
    const uint32_t set = after_gi ? 2u : 1u;
    std::vector<uint32_t> out;
    const char* why = "";
    if (!rt_refl_spirv::patch(spirv, out, lookup(), set, &why)) {
        static std::atomic<bool> told{false};
        if (!lookup().ok && !told.exchange(true)) logf("vk: rt refl: the lookup's module is not usable (%s): off", why);
        return 0;
    }
    spirv.swap(out);
    const int64_t n = ++k.patched;
    if (n == 1 || n == 100 || n % 4000 == 0)
        logf("vk: rt refl: the traced lookup linked into %lld fragment modules (of %lld read from the program cache)", (long long)n,
             (long long)k.modules.load());
    return set;
}

VkDescriptorSetLayout refl_set_layout() {
    if (reflbuf::wanted()) return reflbuf::set_layout();   // (ours, not #727's: the buffer way's set)
    State& k = st();
    std::lock_guard lk(k.mu);
    return make_set_layout(k) ? k.set_layout : VK_NULL_HANDLE;
}

void refl_bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets& at, bool skip) {
    if (reflbuf::wanted()) return reflbuf::bind_set(cmd, p, at);   // (the buffer way keeps its requests of every pixel: a blended draw reads them at its reflection's virtual position, docs/ray-tracing.md, Reflection buffer)   // (ours, not #727's: the buffer way's set)
    State& k = st();
    // (no lock: set_none is made before the first draw is recorded (refl_before_draw), and the frame's flags are the
    // recording thread's own)
    VkDescriptorSet set = k.set_none;
    uint32_t offset = 0;
    if (k.prepared && k.set_scene && scene_sized(at) && at.color[0] == k.scene && at.color[0]->id == k.scene_id)
        set = k.set_scene, offset = skip ? 0u : k.block_offset, k.bound++;   // (skip, ours, not #727's: the block's slot 0 is zeros, "off": the lookup returns the game's before any ray)
    if (!set) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, p.rt_refl, 1, &set, 1, &offset);
}

/// (ours, not #727's) The rows and what they set, for the path mode's first status line
std::string refl_rows_text() {
    const Tune& t = tune();
    static const char* const names[4] = {"Low", "Medium", "High", "Max"};
    char b[400];
    std::snprintf(b, sizeof b, "reflections: %s; Ray-traced reflections row %s, Reflections: max roughness row %s (%d), roughness limit %.2f (metal and glass %.2f), %d ray%s a pixel, switched %s", refl_on() ? "bit 8 on" : "bit 8 off", opts.rt_refl ? "On" : "Off",
                  names[std::clamp(opts.rt_refl_rough, 0, 3)], opts.rt_refl_rough, static_cast<double>(t.rough), static_cast<double>(t.metal_rough), t.rays, t.rays == 1 ? "" : "s", t.off ? "off" : "on");
    return b;
}

// ---- the hooks ---------------------------------------------------------------------------------------------------------

/// Before a draw is recorded (the pass may be open: ended here when something is recorded). The frame's set is made before
/// the first lit draw into the scene's colour; the lit picture is kept once the fog's composite has drawn
void refl_before_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs&, const DrawTargets& at) {
    if (!refl_on()) return;
    State& k = st();
    const uint64_t now = texture_frame_no();
    // (ours, not #727's: after the frame's capture a draw needs nothing of the state but its count, its target's vote and the buffer way's hook, and takes no lock. The votes and the count are a thread-local tally the
    // frame's first draw merges (this hook is the recording thread's own); the buffer way's frame is the one the last locked draw cached. Before the capture, at the fog, with the debug picture on, or with the
    // frame's first draw: the original, under the lock)
    thread_local struct Tally {
        State::Vote votes[4]{};
        uint32_t lit = 0;
    } tally;
    static const bool fast_on = [] { const char* e = getenv("RX_VK_RT_REFL_FAST"); return e && atoi(e) != 0; }();   // (ours: off by default: the full6 run showed no gain, refl_before_draw 1.3 to 1.7 ms against 1.4; the original under the lock is what runs)
    if (fast_on && k.frame == now && k.ready && k.captured && k.asked && p.key != kFog && !tune().debug && !(reflbuf::wanted() && reflbuf::view_mode()) && (!reflbuf::wanted() || k.fast_frame == now)) {
        cost::timed(cost::kReflFast, [&] {
            const bool lit = p.rt_refl != 0;
            const bool sized = scene_sized(at);
            if (sized && lit) {
                for (State::Vote& v : tally.votes)
                    if (v.tex == at.color[0] || !v.tex) {
                        v.tex = at.color[0], v.id = at.color[0]->id, v.draws++;
                        break;
                    }
            }
            const bool scene = sized && at.color[0] == k.scene && at.color[0]->id == k.scene_id;
            if (scene && lit) tally.lit++, k.lit_gen = texture_destroy_generation();
            if (reflbuf::wanted()) {
                reflbuf::Frame fr = k.fast_fr;
                fr.into_scene = scene;
                reflbuf::after_draw(cmd, s, p, at, fr);
            }
        });
        return;
    }
    std::unique_lock<std::mutex> lk(k.mu, std::defer_lock);
    cost::timed(cost::kReflLock, [&] { lk.lock(); });
    for (State::Vote& tv : tally.votes) {   // (the votes and the count of the draws the fast path took, into the state the original's rules read)
        if (!tv.tex) continue;
        for (State::Vote& v : k.votes)
            if (v.tex == tv.tex || !v.tex) {
                v.tex = tv.tex, v.id = tv.id, v.draws += tv.draws;
                break;
            }
        tv = {};
    }
    k.lit_draws += tally.lit, tally.lit = 0;
    if (k.frame != now) new_frame(k, now);
    if (!k.tried) {   // (the "off" set, before any lit program draws)
        struct Disturbed {
            ~Disturbed() { descriptors_disturbed(); }
        } disturbed;
        end_pass(cmd);
        make_once(cmd, k);
    }
    if (!k.ready) return;
    const bool lit = p.rt_refl != 0;
    const bool sized = scene_sized(at);
    if (sized && lit) {   // (which full-size target the lit draws go to: the scene's colour, for the next frame)
        for (State::Vote& v : k.votes)
            if (v.tex == at.color[0] || !v.tex) {
                v.tex = at.color[0], v.id = at.color[0]->id, v.draws++;
                break;
            }
    }
    // (the fog has drawn, and this draw is no longer its: the opaque scene is whole, the translucents and the water not yet in)
    if (k.fog_seen && !k.captured && p.key != kFog) capture(cmd, k);
    // (the debug picture: once the game goes on to its bloom, the first target an eighth of the scene's width or less after
    // the picture was kept. Everything is in the scene's colour by then, the water too, and nothing has read it yet: the
    // copy the tone map reads is drawn after the bloom)
    if (tune().debug && k.captured && !k.shown && at.n && at.width * 8 <= k.width) show(cmd, k);
    else if (reflbuf::wanted() && (reflbuf::view_mode() || reflbuf::sampling_now()) && k.captured && !k.shown && at.n && at.width * 8 <= k.width) show_buffer(cmd, k);   // (ours, not #727's: view=reflection | reflhit)
    const bool scene = sized && at.color[0] == k.scene && at.color[0]->id == k.scene_id;
    if (scene) {
        if (lit && !k.asked) {
            const int made = off() ? 0 : prepare(cmd, k, s, p);
            if (made >= 0) k.asked = true, k.prepared = made > 0;
        }
        if (lit) k.lit_draws++;
        if ((lit && k.asked) || p.key == kFog) {
            k.lit_started = true, k.lit = at.color[0], k.lit_level = at.color_level[0], k.lit_layer = at.color_layer[0];
            if (!k.captured) k.lit_depth = at.depth, k.lit_depth_level = at.depth_level, k.lit_depth_layer = at.depth_layer;
            k.lit_gen = texture_destroy_generation();
        }
        if (p.key == kFog) k.fog_seen = true;
    } else if (k.lit_started && !k.captured && !k.fog_before && !k.fog_seen && k.lit) {
        // (a map with no fog composite: the game has left the scene's target, the opaque world is lit)
        capture(cmd, k);
    }
    if (reflbuf::wanted()) {   // (ours, not #727's: the buffer way's frame work and this draw's class; what it needs of this file's state is handed over, it takes no lock of its own on it)
        reflbuf::Frame fr;
        fr.prepared = k.prepared && k.named.tlas, fr.into_scene = scene, fr.kept = k.kept_frame && now - k.kept_frame <= 2;
        fr.tlas = k.named.tlas, fr.block = k.block, fr.block_offset = k.block_offset, fr.block_range = kBlockStride;
        fr.kept_color = k.color.view, fr.kept_depth = k.depth.view, fr.materials = k.named.materials, fr.alpha_table = k.named.alpha_table, fr.alpha_bits = k.named.alpha_bits;
        k.fast_fr = fr, k.fast_frame = now;   // (ours: what the lock-free path hands the buffer way for the rest of this frame)
        lk.unlock();   // (the buffer way takes its own lock, not this one)
        reflbuf::after_draw(cmd, s, p, at, fr);
    }
}

/// After a dispatch was recorded: the debug picture goes over the scene at the first one after the picture was kept (the
/// exposure's: everything is in the scene's colour by then, the water too, and the tone map has not read it yet)
void refl_after_dispatch(VkCommandBuffer cmd, const NvnState&, const Program&) {
    if (!refl_on() || !tune().debug) return;
    State& k = st();
    std::lock_guard lk(k.mu);
    if (k.frame != texture_frame_no() || !k.captured || k.shown) return;
    show(cmd, k);
}

} // namespace mkwvk::rt
