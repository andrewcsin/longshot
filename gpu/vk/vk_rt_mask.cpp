// The frame's view, and ray-traced ambient occlusion and sun shadows over the game's light mask (vk_rt.h).
//
// The view (rt::view()): the scene's camera, depth target and sun, taken from the first draw of a frame into the scene's
// colour and depth targets (the depth pre-pass), so every part has this frame's before the mask is made (mask_note_draw).
//
// The pass (mask_after_draw): OoT's forward lighting reads its shadows and ambient occlusion from one RGBA8 mask at the
// scene's size, which the full-screen draw d8180bd8c6ecc77b completes (blend MIN, write mask r g a):
//   r  the game's SSAO (compute, half size)                    the ambient light
//   g  the three cascades' shadow, the characters' maps in it  the sun
//   b  the characters' contact shadow (1e26755d, 3427a1db)     the sun, and part of the ambient
//   a  the static world's shadow map (12288 square), 0..25 m   the sun, and the ambient (the baked SH term)
// (measured by forcing each channel, RX_VK_RT_FORCE: docs/ray-tracing.md. The sun is multiplied by g, b and a.)
// Right after that draw, three compute shaders rewrite the mask, as mask_stabilize (vk_draw.cpp) does:
//   shaders/rt_ao_trace.comp     a frame's rays: AO as cosine-weighted rays around a normal taken from the depth, the sun's
//                                shadow as rays inside the sun's disc. Against the scene's top level (rt::scene_tlas, ray
//                                queries) when there is one; else marched against the depth buffer (what is in view only:
//                                screen-space AO and contact shadows), which is also what a GPU without ray tracing gets
//   shaders/rt_ao_temporal.comp  joined with the frames before through the frame before's view-projection, the history
//                                dropped where the depth then is another surface's
//   shaders/rt_ao_apply.comp     smoothed along the surface (a-trous), written into the mask's channels
//
// Switches, all read once at the first frame (RX_VK_RT itself: vk_rt.h; bit 1 AO, bit 2 sun shadows):
//   RX_VK_RT_AO_RAYS=<1-16>        AO rays a texel a frame (2)
//   RX_VK_RT_AO_QUARTER=0          the AO's rays for every texel every frame. Default: one texel of each 2 x 2 block a frame, each
//                                  in turn (the history has them all in four frames): the rays 1.5 -> 0.8-1.0 ms at 4K, the pass 2.0 -> 1.3-1.45 ms
//   RX_VK_RT_AO_RADIUS=<m>         how far an AO ray looks (0.8)
//   RX_VK_RT_AO_STRENGTH=<x>       the occlusion scaled (1), RX_VK_RT_AO_POWER=<x> the result bent (1)
//   RX_VK_RT_AO_FAR=<m>            past this view depth no AO (120; it fades out from half of it): a ray's 0.8 m is under a texel
//                                  there, and what it finds is the seams between distant models, as thin lines
//   RX_VK_RT_AO_FALLOFF=<x>        a hit counts (1 - distance / radius)^x: 0 every hit whole, 1 linear (0.5: the tree house's
//                                  door recess at the Kokiri spawn then reads as the game's SSAO, 0.80; 0.90 at 1)
//   RX_VK_RT_AO_STEPS=<n>, RX_VK_RT_AO_THICKNESS=<m>   the depth march's steps a ray (8) and how thick it takes what is in
//                                  front to be (0.5)
//   RX_VK_RT_SUN_SOFT=<degrees>    the sun's angular radius: the penumbra's width (0.5; the real sun: 0.27)
//   RX_VK_RT_SHADOW_RAYS=<1-8>     sun rays a texel a frame (1)
//   RX_VK_RT_SHADOW_DIST=<m>       how far a sun ray looks (300)
//   RX_VK_RT_SHADOW_BIAS=<x>       the sun ray's start off the surface, times the AO's (1); RX_VK_RT_SHADOW_SLOPE=<x> more
//                                  of it at a grazing sun (1). The offset grows with the view depth: at 2 and 3 it was
//                                  3-12 cm at 10 m, more than the gaps between a fern's leaves, and the plants a few metres
//                                  off lost their own shadows. Kokiri spawn, one frame, texels the game shadows and the rays
//                                  light / the rays shadow and the game lights, 6-20 m: 4.0 / 2.9 % at 2 and 3, 1.1 / 4.4 %
//                                  at 1 and 1; 20-60 m: 5.3 / 8.3 -> 1.6 / 9.5 %
//   RX_VK_RT_CONTACT=<m>, RX_VK_RT_CONTACT_STEPS=<n>, RX_VK_RT_CONTACT_THICKNESS=<m>   the depth march's sun ray: its
//                                  length (0.6), steps (24) and thickness (0.2)
//   RX_VK_RT_BIAS=<x>              a ray's start off the surface, metres per metre of view depth (0.0015)
//   RX_VK_RT_LIFT=<m>              and a traced ray's start lifted by this as well (0.01): over a layer that lies on the
//                                  surface (with RX_VK_RT_AO_MASK=15 the alpha-tested ground cards need 0.03 or more)
//   RX_VK_RT_BACK=<m>              a back face met nearer a traced ray's start than this is not a hit (0.25): the surface the
//                                  ray started under (the top level's ground is not the screen's to the centimetre)
//   RX_VK_RT_LEAF_MIN=<m>          the sun's query of the cards and the foliage starts this far along the ray (0.02), plus
//                                  RX_VK_RT_LEAF_MIN_FAR per metre of view depth (0): a leaf's own card at the ray's start
//   RX_VK_RT_HISTORY=<frames>      frames joined at most (12; 1: none), RX_VK_RT_HISTORY_TOL=<x> the depth's tolerance (0.03)
//   RX_VK_RT_CLAMP=0               the history not bounded by this frame's neighbourhood
//   RX_VK_RT_FILTER=<0-4>          a-trous steps (2)
//   RX_VK_RT_MARCH=1               the depth march even with a top level
//   RX_VK_RT_HYBRID=<bits>         a ray the top level lets through is marched against the depth buffer as well, for what the
//                                  top level does not hold but the screen shows (grass, characters, the ground's patches):
//                                  1 the AO's rays (the default), 2 the sun's (its contact march), 0 neither
//   RX_VK_RT_AO_MARCH_RADIUS=<m>   and how far that march of an AO ray goes (0.4), RX_VK_RT_AO_MARCH_WEIGHT=<x> what its hit
//                                  weighs (0.3; at 1 the grass came out twice as dark as the game's SSAO, and with RX_VK_RT_AO_CONTACT 0.6 still does)
//   RX_VK_RT_SUN_GATE=<lo>,<hi>    a safety net for a broken top level, not a match with the game: the traced shadow is
//                                  written unless it keeps under <lo> (0.25) of the sunlight the game's own mask shows (a
//                                  stray caster between the ground and the sun: a lid over Lake Hylia kept 4 %), back over
//                                  <hi> (0.4); and off over the fourth number (1.25), on again under the third (1.15): the
//                                  top level lacks the world. Real canopy the game's cascades leave out reads 50 % and is
//                                  kept (the Lost Woods). The change is blended over ten frames. 0: no gate. Logged
//   RX_VK_RT_SUN_GATE_FAR=<m>      the gate's reading takes texels nearer than this (80: where the game's cascades begin to
//                                  fade). Past it the rays' shadows are theirs to add: at Lake Hylia the far shore's cliffs,
//                                  which the game leaves lit, read as 21 % of the sunlight lost
//   RX_VK_RT_SUN_CUTOUT=1          (off: a card's own rays meet the card, characters and plants went black) the sun's rays also meet the alpha-tested cards (rt::kCutout: leaves, plants, fences), each
//                                  hit a caster with the chance of its material's mean alpha (rt::scene_materials) times
//                                  RX_VK_RT_CUTOUT_COVER (1): a canopy shadows by its coverage, not as a sheet
//   RX_VK_RT_AO_CONTACT=<k>        deep occlusion deepened, o + k o^2 (1.5). With RX_VK_RT_AO_MARCH_WEIGHT 0.3 and the foliage
//                                  out of the AO's rays (RX_VK_RT_AO_MASK 7), the written AO against the game's SSAO, mean
//                                  where the SSAO is under 0.5 / 0.5-0.8 / over 0.95: a Kakariko house 0.27 0.56 0.98
//                                  (SSAO 0.34 0.68 0.99; before 0.49 0.70 0.98), Link's house 0.32 0.64 0.89 (0.30 0.67 0.99;
//                                  before 0.48 0.71 0.97), the Kokiri spawn 0.44 0.60 0.97 (0.38 0.68 0.99; before 0.49 0.62
//                                  0.96). Radius and strength do not do it: strength 1.5 takes the middle to 0.46 outdoors,
//                                  a radius of 1.6 or 2 greys the open walls (0.89, 0.84 in Link's house)
//   RX_VK_RT_AO_MASK=<n>, RX_VK_RT_SHADOW_MASK=<n>   the instance mask of the AO's and the sun's rays (7 and 223: vk_rt.h's
//                                  kOpaque | kCutout | kSkinned, and with them kFoliage | kCascade | kBlocker | kCaster for the sun)
//   RX_VK_RT_CHANNELS=<rgba>       what goes into each channel, a digit each: 0 the game's, 1 the AO, 2 min(game, AO), 3 the
//                                  sun's shadow, 4 min(game, shadow), 5 one, 6 min(game, shadow) under the sun gate,
//                                  7 one under the sun gate.
//                                  Default: channels_default
//   RX_VK_RT_SUN_FADE=<m>          the traced sun shadow hands over to the game's own value from this view depth to twice
//                                  it (0, the default: none, the traced sun takes the game's place at every distance. The
//                                  game's own sun shadow thins out from 100 m and ends near 120, and past it the rays shadow
//                                  far cliffs the game shows lit: under the fog it does not show in the picture. Of the texels
//                                  past 60 m, the share the rays shadow and the game lights: Lake Hylia 43 %, Kokiri 13 %,
//                                  Kakariko 6 %, the castle gate's field 5 %, Gerudo Valley 1 %, no wrong caster found)
//   RX_VK_RT_SUN_TILT=<deg>, RX_VK_RT_SUN_TURN=<deg>   a test: the sun's direction raised, and turned about the vertical
//   RX_VK_RT_SUN_KEEP=1            debug: the traced shadow added to the game's (the darker of the two) instead of taking
//                                  its place (0, the default: the static map, and the cascades with RX_VK_MESH_SHADERS=
//                                  compute). For comparisons: the rays miss casters the game has (native mesh shaders:
//                                  every plant), and keeping the game's shadow shows what they miss
//   RX_VK_RT_FORCE=<r>,<g>,<b>,<a> a channel forced to a value (-1: not): what each channel does to the picture
//   RX_VK_RT_DEBUG=<name>          a picture in the mask's r g b instead (a frame dump writes it: "rt-mask after"):
//                                  worldpos, normal, ao, shadow, depth, mask_r, mask_g, mask_b, mask_a, count, ao_raw,
//                                  shadow_raw, sun_cmp (the game's sun g x a, the traced, depth / 200 m: one frame's
//                                  comparison), sun_cmp2 (the characters' b, the sun's cosine on the normal, depth / 20 m)
//   RX_VK_RT_AO_INTO_SSAO=0        the AO written over the mask's r after the combine, as before, with the game's SSAO still
//                                  computed under it. Default (1): the game's SSAO compute programs are left out (found by
//                                  what they do: compute, before the frame's combine, writing an R8 storage image half the
//                                  scene's size; 171c34b219c9c1a5, de8569e5db7cab73, bf75a6300919b337 in Kokiri) and the AO
//                                  is traced before the combine and written into the image they wrote (rt_ao_ssao.comp), so
//                                  the combine's upsample and blend take it as theirs. Its own history and images; the sun
//                                  part stays after the combine. The first frame of a place runs the game's SSAO: it is left
//                                  out from the frame after the AO first filled its image. Also AO_INTO_SSAO= in the tune file.
//                                  Measured (1280x720 shots, AO_INTO_SSAO 0 / 1 in one run): Kokiri and Link's
//                                  house differ old / new no more than two old shots do; the mask's r averages 208.8-209.5 /
//                                  208.5-209.1 (Kokiri), 194.6 / 194.8 (Link's house); the frame keeps none of the 5 dispatches
//   RX_VK_RT_AO_QUALITY=<0-4>      the AO's quality step, over the Ray-traced ambient occlusion row's (opts.rt_ao):
//                                  4 Ultra the rays as tuned (AO_RAYS) at the scene's size, today's look; 3 High half the
//                                  rays; 2 Medium the rays at half the scene's size each way (with AO_INTO_SSAO, whose image
//                                  is half size itself; else High's); 1 Low half the rays at half size; 0 Off: the game's own
//                                  SSAO, not left out. Also AO_QUALITY= in the tune file, live
//   RX_VK_RT_TUNE=<file>           development: "NAME=value" lines (the names above without RX_VK_RT_, and BITS=<n> for the
//                                  pass's own AO / shadow bits), read again every 20 frames: tuning without a restart
//   RX_VK_RT_PROBE=<frames>        every that many frames, what the mask's programs are drawn with, logged
// Free when RX_VK_RT is unset: the hooks are not called (rt::on()).
#include "vk_rt.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "vk_dump.h"
#include "rt_toggle.h"   // (the Ray tracing: show row and its key)
#include "rt_views.h"    // (the Ray tracing: view row and its key)
#include "vk_rt_scene_who.h"   // (ours, not #727's)
#include "vk_rt_show.h"  // (the Ray tracing: view row's own pictures)
#include "vk_menu.h"   // (opts.rt_ao: the AO's quality step)
#include "rt_look.h"   // (ours: the look rows' values, the AO strength, the sun shadows' softness and smoothing)
#include "vk_gprof.h"
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_ao_apply_comp_spv.h"
#include "shaders/rt_ao_ssao_comp_spv.h"
#include "shaders/rt_ao_temporal_comp_spv.h"
#include "shaders/rt_ao_trace_comp_spv.h"
#include "shaders/rt_ao_trace_rq_comp_spv.h"
#include "shaders/rt_ao_trace_rq_plain_comp_spv.h"
#include "vk_rt_hit.h"   // (the cut-outs' bits, where the device has no micromaps)
#include "vk_rt_alphax.h"   // (ours, not #727's: and their exact test in the game's texture)
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt {
namespace {

constexpr uint64_t kCombine = 0xd8180bd8c6ecc77bull;   // (Kokiri Forest's draw that completes the light mask: mask_after_draw)
constexpr uint32_t kBlendMin = 4;                       // (NVN's blend equation MIN, as the mask's draws have it)

int env_int(const char* name, int otherwise) {
    const char* e = getenv(name);
    return e && *e ? atoi(e) : otherwise;
}

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0;
};

struct Pipe {
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    bool tried = false;
    bool textures = false;   // (ours, not #727's: the layout has the bindless table of textures as its set 1, rt_alpha.glsl's EXACT)
};

/// The pass's numbers (the switches in this file's head)
struct Tune {
    float bits = -1;   // (the pass's own AO / shadow bits; < 0: RX_VK_RT's)
    float ao_rays = 2, ao_radius = 0.8f, ao_strength = 1, ao_power = 1, ao_falloff = 0.5f, ao_steps = 8, ao_thickness = 0.5f, ao_march_radius = 0.4f, ao_march_weight = 0.3f, ao_far = 120, ao_quarter = 1, ao_contact = 1.5f;
    float sun_soft = 0.5f, shadow_rays = 1, shadow_dist = 300, shadow_bias = 1, shadow_slope = 1;
    float contact = 0.6f, contact_steps = 24, contact_thickness = 0.2f;
    float bias = 0.0015f, lift = 0.01f, back = 0.25f, leaf_min = 0.02f, leaf_min_far = 0;
    float history = 12, history_tol = 0.03f, clamp = 1, filter = 2;
    float march = 0, hybrid = 1, cutout = 0, cutout_cover = 1;
    float ao_into_ssao = 1;   // (RX_VK_RT_AO_INTO_SSAO: the AO into the game's SSAO image, its programs left out)
    float ao_quality = -1;    // (RX_VK_RT_AO_QUALITY: 0 Off to 4 Ultra; -1: the menu row's step, opts.rt_ao)
    // (vk_rt.h's instance masks, for rays that honour opacity micromaps. The AO: the solid world, the characters, the
    // alpha-tested cards and the mesh-shader foliage (both cut by their alpha in the structure), 0x17. The sun: those and
    // what only the cascades drew, the casters outside the view, 0x1f. (The dark foreground once blamed on kCascade's
    // shadow blockers was the environment probe's mesh draws in the top level, scene's 10230f9: with it the Kokiri spawn
    // reads the same with and without kCascade.) kLate (sheets over the paths, a frame late) is in neither)
    // (kCaster, scene's a736075: the world's geometry outside the camera's view, what stands behind or over the camera
    // between a point and the sun: the sun's alone, 0x9f)
    float ao_mask = kOpaque | kCutout | kSkinned,   // (not kFoliage: see RX_VK_RT_AO_CONTACT)
          // (0xdf, all of them. Measured in Hyrule Field by leaving classes out: the gorge's exit needs kCaster, the walls
          // outside the view (98 % of the game's sunlight kept with it, 142-149 % without); inside the tunnel next to it
          // kCaster and kCascade each take light the game shows (41-43 % with either, 72 % with neither), and no mask serves
          // both places: the tunnel is left to the sun gate, which keeps the game's own shadow there)
          shadow_mask = kOpaque | kCutout | kSkinned | kCascade | kFoliage | kBlocker | kCaster;
    float sun_gate[4] = {0.25f, 0.4f, 1.15f, 1.25f}, sun_log = 0, sun_gate_far = 80, sun_keep = 0, sun_fade = 0, sun_tilt = 0, sun_turn = 0;   // (sun_log, RX_VK_RT_SUN_LOG=1: the share logged every 120 frames)
    float force[4] = {-1, -1, -1, -1};
    int chan[4] = {-1, -1, -1, -1};   // (< 0: channels_default)
    int debug = 0;
};

struct State {
    Texture* pt_mask_tex = nullptr;   // (ours, not #727's: the combine's target of this frame: the light mask, for the path-traced mode's occlusion)
    uint32_t pt_mask_level = 0, pt_mask_layer = 0;
    uint64_t pt_mask_frame = 0;
    std::mutex mu;
    View view;
    bool have_last = false;
    float last_vp[16]{};      // (the frame before's view-projection, as drawn)
    float last_jitter[2]{};
    uint64_t last_frame = 0;
    uint64_t depth_gen = 0;   // (texture_destroy_generation when the depth was taken)
    // (ours: the scene-formatted targets with a depth by size, the draws a frame and the frame before's: a target of another size than the established scene is taken as the scene only when it was drawn into by 64 draws
    // the frame before and the established scene by under 16: a loading screen, the map or a menu at the output's size holds a few draws and never becomes the scene)
    struct SizeCount { uint64_t area = 0; uint32_t now_n = 0, prev_n = 0; } size_counts[6];
    uint64_t size_frame = 0, size_refused = 0;
    uint64_t big_area = 0;    // (ours: the largest scene-formatted target with a depth seen so far: the main scene's; a target a quarter of it or less, the game's small 128 x 128 scene, is never the view)
    bool told = false;
    // (the pass)
    Tune tune;
    bool tune_read = false;
    uint64_t tune_frame = 0;
    Pipe trace, trace_rq, temporal, apply, ssao_write;
    VkSampler point = VK_NULL_HANDLE;
    // (a pass's own images and history: [0] the pass after the combine, [1] the AO's before it, into the game's SSAO image)
    struct Part {
        Image cur, nrm, hist[2], tmp[2];
        int hist_at = 0;              // (the history the last pass wrote)
        uint64_t pass_frame = 0;      // (the frame it ran in; 0: never)
        int traced = -1;              // (how the last pass traced: 0 the depth march, 1 ray queries)
        int bits = -1;                // (what the last pass wrote: kAO | kShadow)
        int quality = -1;             // (the AO's quality step it ran at, and its size: ao_quality_of)
        uint32_t width = 0;
    } parts[2];
    uint64_t passes = 0;
    uint64_t combine = 0;         // (the program that completed the mask last: logged when it changes)
    // (the game's SSAO: the image its last dispatch of the frame wrote, which the combine reads; when the AO last filled it;
    // the programs found, logged once each)
    Texture* ssao = nullptr;
    uint32_t ssao_level = 0, ssao_layer = 0;
    uint64_t ssao_seen = 0, ssao_written = 0, ssao_left_out = 0, combine_frame = 0;
    VkImage ssao_written_image = VK_NULL_HANDLE;
    VkImageView ssao_view = VK_NULL_HANDLE;
    VkImage ssao_view_image = VK_NULL_HANDLE;
    uint32_t ssao_view_level = 0, ssao_view_layer = 0;
    uint64_t ssao_view_gen = 0;
    std::vector<uint64_t> ssao_programs;
    struct Upload {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        void* map = nullptr;
    } uploads[8];                 // (the parameters: a ring, one in use stays so for the frames in flight)
    int upload_at = 0;
    // (the sun gate: the frame's sunlight with the game's own shadow and with the traced one, summed by rt_ao_apply.comp into
    // a buffer the CPU reads a frame later; what share the traced one keeps, smoothed; how much of it is let in)
    Upload sums;
    float sun_kept = 1.0f, sun_gate = 1.0f;
    bool sun_on = true;
    int sun_past = 0;             // (frames in a row the reading asked for the other side)
    float sun_eye[3]{}, sun_dir[3]{};   // (the frame before's eye and view axis: a cut is not read)
    int sun_told = -1;
    uint64_t sun_told_frame = 0;
    Upload no_materials;          // (4096 records of 1: bound while the scene part has no materials yet)
    VkImageView depth_view = VK_NULL_HANDLE, mask_view = VK_NULL_HANDLE;
    VkImage depth_image = VK_NULL_HANDLE, mask_image = VK_NULL_HANDLE;
    uint32_t mask_level = 0, mask_layer = 0;
    uint64_t views_gen = 0;
    struct Dead { uint64_t frame; std::function<void()> free; };
    std::vector<Dead> dead;       // (what work in flight may still use: freed a few frames on)
    const char* reason = nullptr;
};
State& st() {
    static State& s = *new State;
    return s;
}

/// A 4 x 4 inverse in doubles (row major either way), as vk_dlss.cpp's fg_inverse: the view-projection's far plane is 1e5 away
/// and its near 0.1, which floats do not invert to a pixel
bool inverse(const float* m, double* inv) {
    double a[16];
    for (int i = 0; i < 16; i++) a[i] = m[i];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    const double det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    if (!(det > 1e-30 || det < -1e-30) || !std::isfinite(det)) return false;
    for (int i = 0; i < 16; i++) inv[i] /= det;
    return true;
}

// ---- RX_VK_RT_PROBE=<frames>: every that many frames, what the programs of the mask are drawn with, logged ----------------
int probe_every() {
    static const int n = env_int("RX_VK_RT_PROBE", 0);
    return n;
}
bool probe_frame() {
    const int n = probe_every();
    return n > 0 && texture_frame_no() % (uint64_t)n == (uint64_t)n / 2;
}
void probe_floats(const char* what, uint64_t addr, uint64_t size, uint32_t first, uint32_t count) {
    if (!addr || (uint64_t)(first + count) * 4 > size) return;
    std::vector<float> f(count);
    if (!memory_read_as_submitted(addr + (uint64_t)first * 4, f.data(), (uint64_t)count * 4)) return;
    std::string line;
    char b[48];
    for (uint32_t i = 0; i < count; i++) {
        if (i % 4 == 0) snprintf(b, sizeof b, " [%u]", first + i), line += b;
        snprintf(b, sizeof b, " %.6g", f[i]), line += b;
    }
    logf("vk: rt-probe %s +%#x:%s", what, first * 4, line.c_str());
}
void probe_draw(const NvnState& s, const Program& p, const DrawTargets& at) {
    static uint64_t frame = 0;
    static int cascades = 0, scenes = 0, lights = 0;
    static uint64_t seen[64];
    static int nseen = 0;
    const uint64_t now = texture_frame_no();
    if (now != frame) frame = now, cascades = scenes = lights = nseen = 0;
    const auto once = [&] {
        for (int i = 0; i < nseen; i++)
            if (seen[i] == p.key) return false;
        if (nseen < 64) seen[nseen++] = p.key;
        return true;
    };
    const nvn_p_bind_buf& v0 = s.ubo[0][0];
    char head[200];
    snprintf(head, sizeof head, "f%llu prog %016llx %ux%u n%d c0 fmt %d depth fmt %d layer %u", (unsigned long long)now,
             (unsigned long long)p.key, at.width, at.height, at.n, (int)at.color_format[0], (int)at.depth_format, at.depth_layer);
    if (!at.n && at.depth && at.depth_format == VK_FORMAT_D16_UNORM && cascades < 4 && once()) {   // (a cascade's pass)
        cascades++;
        logf("vk: rt-probe cascade %s vs ubo0 %#llx+%#llx", head, (unsigned long long)v0.addr, (unsigned long long)v0.size);
        probe_floats("cascade vs0", v0.addr, v0.size, 0, 0x130 / 4);
    }
    if (at.n && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && at.depth && at.width >= 1280 && scenes < 1) {
        scenes++;
        logf("vk: rt-probe scene %s vs ubo0 %#llx+%#llx", head, (unsigned long long)v0.addr, (unsigned long long)v0.size);
        probe_floats("scene vs0", v0.addr, v0.size, 0, 0x130 / 4);
    }
    const bool mask_prog = at.n && at.color_format[0] == VK_FORMAT_R8G8B8A8_UNORM && st().view.valid &&
                           at.width == st().view.width && at.height == st().view.height;
    const bool light_prog = p.key == 0x1a8719e2daaab273ull || p.key == 0xb41334d638259d9eull;
    if ((mask_prog || (light_prog && lights < 2)) && once()) {
        if (light_prog) lights++;
        uint64_t blend0 = 0;
        std::memcpy(&blend0, &s.blend[0], sizeof blend0);
        uint32_t color = 0;
        std::memcpy(&color, &s.color, sizeof color);
        logf("vk: rt-probe %s %s blend0 %#llx (src_rgb %u dst_rgb %u eq_rgb %u src_a %u dst_a %u eq_a %u) color %#x chmask %#x; "
             "textures:%s", mask_prog ? "mask" : "light", head, (unsigned long long)blend0, (unsigned)s.blend[0].src_rgb,
             (unsigned)s.blend[0].dst_rgb, (unsigned)s.blend[0].eq_rgb, (unsigned)s.blend[0].src_a, (unsigned)s.blend[0].dst_a,
             (unsigned)s.blend[0].eq_a, color, s.chmask.mask, program_textures(s, p).c_str());
        for (int i = 0; i < 6; i++)
            if (s.ubo[1][i].addr)
                logf("vk: rt-probe   fs ubo%d %#llx+%#llx", i, (unsigned long long)s.ubo[1][i].addr, (unsigned long long)s.ubo[1][i].size);
        if (p.key == kCombine) {
            const nvn_p_bind_buf &c3 = s.ubo[1][0], &c4 = s.ubo[1][1], &c5 = s.ubo[1][2];
            probe_floats("combine c3", c3.addr, c3.size, 0, 80);
            probe_floats("combine c3", c3.addr, c3.size, 480, 4);
            probe_floats("combine c3", c3.addr, c3.size, 3084, 100);
            probe_floats("combine c4", c4.addr, c4.size, 88, 8);
            probe_floats("combine c4", c4.addr, c4.size, 252, 16);
            probe_floats("combine c4", c4.addr, c4.size, 444, 8);
            probe_floats("combine c5", c5.addr, c5.size, 0, 12);
        }
    }
}

// ---- the pass's switches ------------------------------------------------------------------------------------------------
struct Named { const char* name; float Tune::* field; };
const Named kNamed[] = {
    {"BITS", &Tune::bits}, {"AO_RAYS", &Tune::ao_rays}, {"AO_RADIUS", &Tune::ao_radius}, {"AO_STRENGTH", &Tune::ao_strength},
    {"AO_POWER", &Tune::ao_power}, {"AO_FALLOFF", &Tune::ao_falloff}, {"AO_STEPS", &Tune::ao_steps},
    {"AO_THICKNESS", &Tune::ao_thickness}, {"AO_MARCH_RADIUS", &Tune::ao_march_radius}, {"AO_MARCH_WEIGHT", &Tune::ao_march_weight}, {"LIFT", &Tune::lift}, {"SUN_LOG", &Tune::sun_log}, {"SUN_GATE_FAR", &Tune::sun_gate_far}, {"SUN_KEEP", &Tune::sun_keep}, {"SUN_FADE", &Tune::sun_fade}, {"SUN_TILT", &Tune::sun_tilt}, {"SUN_TURN", &Tune::sun_turn}, {"BACK", &Tune::back}, {"LEAF_MIN", &Tune::leaf_min}, {"LEAF_MIN_FAR", &Tune::leaf_min_far}, {"AO_FAR", &Tune::ao_far}, {"AO_QUARTER", &Tune::ao_quarter}, {"AO_CONTACT", &Tune::ao_contact}, {"SUN_SOFT", &Tune::sun_soft}, {"SHADOW_RAYS", &Tune::shadow_rays},
    {"SHADOW_DIST", &Tune::shadow_dist}, {"SHADOW_BIAS", &Tune::shadow_bias}, {"SHADOW_SLOPE", &Tune::shadow_slope},
    {"CONTACT", &Tune::contact}, {"CONTACT_STEPS", &Tune::contact_steps}, {"CONTACT_THICKNESS", &Tune::contact_thickness},
    {"BIAS", &Tune::bias}, {"HISTORY", &Tune::history}, {"HISTORY_TOL", &Tune::history_tol}, {"CLAMP", &Tune::clamp},
    {"FILTER", &Tune::filter}, {"MARCH", &Tune::march}, {"HYBRID", &Tune::hybrid}, {"SUN_CUTOUT", &Tune::cutout}, {"CUTOUT_COVER", &Tune::cutout_cover}, {"AO_MASK", &Tune::ao_mask}, {"SHADOW_MASK", &Tune::shadow_mask},
    {"AO_INTO_SSAO", &Tune::ao_into_ssao}, {"AO_QUALITY", &Tune::ao_quality},
};
int debug_of(const char* name) {   // (shaders/rt_ao_common.glsl kDebug*)
    static const char* const names[] = {"", "worldpos", "normal", "ao", "shadow", "depth", "mask_r", "mask_g", "mask_b", "mask_a",
                                        "count", "ao_raw", "shadow_raw", "sun_cmp", "sun_cmp2"};
    for (int i = 1; i < (int)(sizeof names / sizeof names[0]); i++)
        if (!strcmp(name, names[i])) return i;
    return 0;
}
void tune_set(Tune& t, const char* name, const char* value) {
    for (const Named& n : kNamed)
        if (!strcmp(n.name, name)) {
            const float v = (float)atof(value);
            if (std::isfinite(v)) t.*n.field = v;
            return;
        }
    if (!strcmp(name, "CHANNELS")) {
        for (int i = 0; i < 4 && value[i]; i++) t.chan[i] = value[i] >= '0' && value[i] <= '5' ? value[i] - '0' : -1;
    } else if (!strcmp(name, "FORCE")) {
        const char* q = value;
        for (int i = 0; i < 4 && *q; i++) {
            char* end;
            const float v = strtof(q, &end);
            if (end == q) break;
            t.force[i] = std::isfinite(v) ? v : -1.0f;
            q = *end ? end + 1 : end;
        }
    } else if (!strcmp(name, "SUN_GATE")) {
        const int n = sscanf(value, "%f,%f,%f,%f", &t.sun_gate[0], &t.sun_gate[1], &t.sun_gate[2], &t.sun_gate[3]);
        if (n < 2) t.sun_gate[1] = t.sun_gate[0] + 0.25f;
        if (n < 4) t.sun_gate[2] = 1.15f, t.sun_gate[3] = 1.25f;
    } else if (!strcmp(name, "DEBUG")) {
        t.debug = debug_of(value);
    }
}
/// The switches of this file's head, from the environment
void tune_env(Tune& t) {
    char name[64];
    for (const Named& n : kNamed) {
        snprintf(name, sizeof name, "RX_VK_RT_%s", n.name);
        if (!strcmp(n.name, "BITS")) continue;   // (RX_VK_RT itself)
        if (const char* e = getenv(name); e && *e) tune_set(t, n.name, e);
    }
    if (const char* e = getenv("RX_VK_RT_CHANNELS")) tune_set(t, "CHANNELS", e);
    if (const char* e = getenv("RX_VK_RT_FORCE")) tune_set(t, "FORCE", e);
    if (const char* e = getenv("RX_VK_RT_SUN_GATE")) tune_set(t, "SUN_GATE", e);
    t.debug = debug_of(debug_view());
}
/// RX_VK_RT_TUNE's file over them: "NAME=value" lines ('#': a comment)
void tune_file(Tune& t, const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char* q = line;
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '#' || *q == '\r' || *q == '\n' || !*q) continue;
        char* eq = strchr(q, '=');
        if (!eq) continue;
        *eq = 0;
        char* v = eq + 1;
        for (char* e = v + strlen(v); e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); e--) e[-1] = 0;
        tune_set(t, q, v);
    }
    fclose(f);
}

/// What goes into the mask's channels (kChan* of shaders/rt_ao_common.glsl) when RX_VK_RT_CHANNELS does not say.
/// r: the AO takes the SSAO's place outright.
/// a: the sun's shadow traced against the top level takes the place of the static world's shadow map: the same shadows
/// (the two pictures agree to the texel on walls and roofs), without the map's blur or its 25 m range. Marched against the
/// depth buffer it only knows what is in view, so the darker of it and the map's stays.
/// g and b, the cascades and the characters' own maps, stay the game's: they hold what the top level does not yet (the
/// characters, casters outside the view, leaves with their alpha), and the sun is multiplied by all three, so their shadows
/// are in the picture either way. With a top level that holds everything, RX_VK_RT_CHANNELS=1353 is ray tracing alone
/// With the foliage in the top level (the game run with RX_VK_MESH_SHADERS=compute: the grass, the leaves and the
/// alpha-tested cards, cut by their alpha) the rays have the cascades' casters: the traced shadow takes g's place too, and
/// every sun shadow in the picture is the rays'. Measured live at the Kokiri spawn after scene's 10230f9 (the environment
/// probe's mesh draws had been in the top level, misplaced over the foreground: 43-65 % kept before it): the rays alone keep
/// 109-111 % of the game's sunlight, a alone 97 %; walking, 110-149 % (over 100: shadows of the game's that the rays do not
/// have). Native mesh shaders take the foliage too through the scene part's capture (foliage_traced); with it off g stays the cascades'
/// The mesh-shader foliage is in the scene's top level: with RX_VK_MESH_SHADERS=compute (its fallback draws), or natively by the
/// scene part's capture-only fallback runs (RX_VK_RT_NATIVE_MESH, on by default); RX_VK_RT_MESH=0 takes neither (the scene
/// part's own switches, read the same way). Where the capture does not work after all, the sun gate keeps the game's shadow
bool foliage_traced() {
    static const bool on = [] {
        const auto flag = [](const char* n) { const char* e = getenv(n); return !e || atoi(e) != 0; };
        const char* e = getenv("RX_VK_MESH_SHADERS");
        const bool compute = e && !strcmp(e, "compute");
        return flag("RX_VK_RT_MESH") && (compute || flag("RX_VK_RT_NATIVE_MESH"));
    }();
    return on;
}
/// Keep (RX_VK_RT_SUN_KEEP=1, a debug switch; off by default, the traced shadow takes the game's place): the traced shadow is added to the game's, the darker of the two, so no shadow the
/// game draws is lost: the rays alone miss 15 % of the picture's shadow at the Kokiri spawn with native mesh shaders (every
/// plant: a mesh stage's output cannot be captured) and 6 % with the foliage traced, against the cascades and the static
/// map (4K, one frame). What the rays add: the static map's 25 m and the cascades' 80-160 m are no limit, casters the maps
/// miss, contact-hard edges. The sun gate still takes it back where it removes too much of the game's sunlight. Only a
/// takes it, in both mesh modes: the sun is g times a, and the darker of the game's and the traced in both would count the
/// rays twice (a penumbra squared: 9.1 % of the Kokiri picture's sunlight lost against 7.7 % this way, compute mode)
void channels_default(int bits, bool traced, bool keep, int chan[4]) {
    // (everything traced: the sun is times g, b and a, so the traced shadow goes into a alone, once, and the cascades' g and
    // the characters' b are one: Link's and the others' shadows are the rays' (they are skinned in the top level), nothing is
    // shadowed twice and a penumbra is not squared. All three under the sun gate and the far hand-over)
    const bool all = bits & kShadow && traced && foliage_traced() && !keep;
    chan[0] = bits & kAO ? 1 : 0;
    // (ours, not #727's: the traced shadow into g as well, 3 where #727 has 7. Seen in the Market on 2026-11-16: with a alone a
    // character 30 m off casts nothing on the ground while a planter beside her does, and with RX_VK_RT_CHANNELS=1353 she
    // casts: the lit programs stop taking a past the static map's range, where their far map has the static world only, and g
    // is taken at every distance. The price is the squared penumbra the note above avoids, where both are taken)
    chan[1] = all ? 3 : 0;
    chan[2] = all ? 7 : 0;
    chan[3] = bits & kShadow ? (traced ? (keep ? 6 : 3) : 4) : 0;
}

// ---- the pass's images, views and pipelines -------------------------------------------------------------------------------
void later(std::function<void()> f) { st().dead.push_back({texture_frame_no(), std::move(f)}); }
void free_dead() {
    State& s = st();
    const uint64_t now = texture_frame_no();
    for (size_t i = 0; i < s.dead.size();) {
        if (now - s.dead[i].frame > 4) {
            s.dead[i].free();
            s.dead[i] = std::move(s.dead.back());
            s.dead.pop_back();
        } else {
            i++;
        }
    }
}

/// An image of ours at the scene's size, made again when that changes and cleared when made (a history's count of 0)
bool make_image(VkCommandBuffer cmd, Image& im, VkFormat format, uint32_t w, uint32_t h, bool* fresh) {
    if (im.image && im.format == format && im.width == w && im.height == h) return true;
    if (im.image) {
        const Image old = im;
        later([old] {
            vkDestroyImageView(dev.device, old.view, nullptr);
            destroy_image(old.image, old.memory);
        });
        im = {};
    }
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ic.imageType = VK_IMAGE_TYPE_2D, ic.format = format, ic.extent = {w, h, 1}, ic.mipLevels = 1, ic.arrayLayers = 1;
    ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
    ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image(ic, im.image, im.memory)) return im = {}, false;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = im.image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = format;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev.device, &vc, nullptr, &im.view) != VK_SUCCESS) {
        destroy_image(im.image, im.memory);
        return im = {}, false;
    }
    im.format = format, im.width = w, im.height = h;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};   // (UNDEFINED -> GENERAL, once)
    b.srcStageMask = VK_PIPELINE_STAGE_2_NONE, b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im.image, b.subresourceRange = vc.subresourceRange;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &di);
    const VkClearColorValue zero{};
    vkCmdClearColorImage(cmd, im.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &vc.subresourceRange);
    *fresh = true;
    return true;
}

/// One compute pipeline with push descriptors, tried once
bool make_pipe(Pipe& p, const uint32_t* code, size_t size, const VkDescriptorType* types, uint32_t n, uint32_t push, const char* what, bool textures = false) {
    if (p.pipe) return true;
    if (p.tried) return false;
    p.tried = true;
    VkDescriptorSetLayoutBinding b[10]{};
    for (uint32_t i = 0; i < n; i++) b[i] = {i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = n, li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &p.set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkDescriptorSetLayout sets[2] = {p.set, alphax::texture_layout()};
    pi.setLayoutCount = textures ? 2 : 1, pi.pSetLayouts = sets, p.textures = textures;
    if (push) pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &p.layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = size, mi.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = p.layout;
    const VkResult r = vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipe);
    vkDestroyShaderModule(dev.device, m, nullptr);
    if (r != VK_SUCCESS) {
        logf("vk: rt mask: the %s pipeline was not made (%d)", what, (int)r);
        return p.pipe = VK_NULL_HANDLE, false;
    }
    return true;
}

constexpr VkDescriptorType kU = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kS = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                           kI = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kA = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;

bool make_pipes() {
    State& k = st();
    const VkDescriptorType ssao_types[3] = {kU, kS, kI};
    const VkDescriptorType trace[4] = {kU, kS, kI, kI}, temporal[5] = {kU, kS, kS, kS, kI}, apply[7] = {kU, kS, kS, kI, kI, kS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    if (!make_pipe(k.trace, RT_AO_TRACE_COMP_SPV, sizeof RT_AO_TRACE_COMP_SPV, trace, 4, 0, "depth march") ||
        !make_pipe(k.temporal, RT_AO_TEMPORAL_COMP_SPV, sizeof RT_AO_TEMPORAL_COMP_SPV, temporal, 5, 0, "history") ||
        !make_pipe(k.apply, RT_AO_APPLY_COMP_SPV, sizeof RT_AO_APPLY_COMP_SPV, apply, 7, 8, "filter") ||
        !make_pipe(k.ssao_write, RT_AO_SSAO_COMP_SPV, sizeof RT_AO_SSAO_COMP_SPV, ssao_types, 3, 0, "SSAO write"))
        return false;
    if (!k.point) {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(dev.device, &si, nullptr, &k.point) != VK_SUCCESS) return k.point = VK_NULL_HANDLE, false;
    }
    return true;
}
/// The ray query build of the trace: only where the scene part enabled ray queries on the device (scene_supported). The one
/// that declares opacity micromaps where the scene cuts cards with them (scene_cuts: the device has VK_EXT_opacity_micromap),
/// the plain one otherwise: a module with that capability is invalid on a device without the extension
bool make_rq_pipe() {
    const VkDescriptorType types[9] = {kU, kS, kI, kI, kA, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    size_t exact_words = 0;
    if (const uint32_t* exact = scene_alpha() ? alphax::ao_shader(&exact_words) : nullptr)   // (ours, not #727's: the build that also looks at the texture where the bits cover)
        return make_pipe(st().trace_rq, exact, exact_words * 4, types, 9, 0, "ray query, cut-outs by their bits and the texture", true);
    if (scene_alpha()) {   // (no micromaps and RX_VK_RT_ALPHA: the cut-outs' bits are tested in the rays, with the table and the bits as two more buffers)
        size_t words = 0;
        const uint32_t* code = alphax::ao_shader_plain(&words);   // (ours, not #727's: hit::ao_shader's build plus the blocker rule, rt_ao_trace.comp sun_drop)
        return make_pipe(st().trace_rq, code, words * 4, types, 8, 0, "ray query, cut-outs by their bits");
    }
    if (scene_cuts())
        return make_pipe(st().trace_rq, RT_AO_TRACE_RQ_COMP_SPV, sizeof RT_AO_TRACE_RQ_COMP_SPV, types, 6, 0, "ray query");
    return make_pipe(st().trace_rq, RT_AO_TRACE_RQ_PLAIN_COMP_SPV, sizeof RT_AO_TRACE_RQ_PLAIN_COMP_SPV, types, 6, 0,
                     "ray query, no micromaps");
}

/// The scene depth's view for sampling and the mask's for storing, kept while they are the same images and no texture went
bool make_views(Texture* depth, Texture* mask, uint32_t level, uint32_t layer) {
    State& k = st();
    const uint64_t gen = texture_destroy_generation();
    if (k.views_gen != gen || k.depth_image != depth->image || k.mask_image != mask->image || k.mask_level != level ||
        k.mask_layer != layer) {
        const VkImageView d = k.depth_view, m = k.mask_view;
        if (d || m)
            later([d, m] {
                if (d) vkDestroyImageView(dev.device, d, nullptr);
                if (m) vkDestroyImageView(dev.device, m, nullptr);
            });
        k.depth_view = k.mask_view = VK_NULL_HANDLE;
        k.depth_image = k.mask_image = VK_NULL_HANDLE;
        VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vc.image = depth->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = depth->format;
        vc.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(dev.device, &vc, nullptr, &k.depth_view) != VK_SUCCESS) return k.depth_view = VK_NULL_HANDLE, false;
        vc.image = mask->image, vc.format = VK_FORMAT_R8G8B8A8_UNORM;
        vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, layer, 1};
        if (vkCreateImageView(dev.device, &vc, nullptr, &k.mask_view) != VK_SUCCESS) {
            vkDestroyImageView(dev.device, k.depth_view, nullptr);
            return k.depth_view = k.mask_view = VK_NULL_HANDLE, false;
        }
        k.depth_image = depth->image, k.mask_image = mask->image, k.mask_level = level, k.mask_layer = layer, k.views_gen = gen;
    }
    return true;
}

/// The game's SSAO image's view for storing (R8), kept while it is the same image and no texture went
bool make_ssao_view() {
    State& k = st();
    const uint64_t gen = texture_destroy_generation();
    Texture* t = k.ssao;
    if (!t || !t->image) return false;
    if (k.ssao_view && k.ssao_view_gen == gen && k.ssao_view_image == t->image && k.ssao_view_level == k.ssao_level &&
        k.ssao_view_layer == k.ssao_layer)
        return true;
    if (const VkImageView old = k.ssao_view) later([old] { vkDestroyImageView(dev.device, old, nullptr); });
    k.ssao_view = VK_NULL_HANDLE, k.ssao_view_image = VK_NULL_HANDLE;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = t->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = VK_FORMAT_R8_UNORM;
    vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, k.ssao_level, 1, k.ssao_layer, 1};
    if (vkCreateImageView(dev.device, &vc, nullptr, &k.ssao_view) != VK_SUCCESS) return k.ssao_view = VK_NULL_HANDLE, false;
    k.ssao_view_image = t->image, k.ssao_view_level = k.ssao_level, k.ssao_view_layer = k.ssao_layer, k.ssao_view_gen = gen;
    return true;
}

/// shaders/rt_ao_common.glsl's RtMaskParams (std140: every member a multiple of 16 bytes)
struct Params {
    float inv_view_proj[16], view_proj[16], prev_view_proj[16];
    float eye[4], sun[4], depth_ab[4];
    int32_t size_frame[4];
    float ao[4], ao2[4], shadow[4], shadow2[4], temporal[4], force[4];
    int32_t mode[4], chan[4];
    float extra[4], extra2[4], extra3[4];
};
static_assert(sizeof(Params) == 432, "RtMaskParams");

void not_now(const char* why) {   // (why, when it changes)
    State& k = st();
    if (why != k.reason) logf("vk: rt mask: the game's own mask stays (%s)", why), k.reason = why;
}

struct Bind {
    VkWriteDescriptorSet w[10]{};
    VkDescriptorImageInfo image[10]{};
    VkDescriptorBufferInfo buffer{};
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    uint32_t n = 0;
    VkWriteDescriptorSet& next(VkDescriptorType type) {
        VkWriteDescriptorSet& x = w[n];
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstBinding = n, x.descriptorCount = 1, x.descriptorType = type;
        return n++, x;
    }
    void params(VkBuffer b) { buffer = {b, 0, sizeof(Params)}, next(kU).pBufferInfo = &buffer; }
    void sampled(VkImageView v) { image[n] = {st().point, v, VK_IMAGE_LAYOUT_GENERAL}, w[n].pImageInfo = &image[n], next(kS); }
    void stored(VkImageView v) { image[n] = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL}, w[n].pImageInfo = &image[n], next(kI); }
    VkDescriptorBufferInfo records{};
    void stored_buffer(VkBuffer b, VkDeviceSize bytes) {
        records = {b, 0, bytes}, next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &records;
    }
    VkDescriptorBufferInfo alpha_table{}, alpha_bits{}, alpha_exact{};   // (rt::hit's: the instances' table and the cut-outs' bits; ours: the exact test's records)
    void exact(VkBuffer b) { alpha_exact = {b, 0, VK_WHOLE_SIZE}, next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &alpha_exact; }
    void alpha(VkBuffer table, VkBuffer bits) {
        alpha_table = {table, 0, VK_WHOLE_SIZE}, alpha_bits = {bits, 0, VK_WHOLE_SIZE};
        next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &alpha_table;
        next(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &alpha_bits;
    }
    void scene(VkAccelerationStructureKHR a) {
        tlas = a, as.accelerationStructureCount = 1, as.pAccelerationStructures = &tlas;
        next(kA).pNext = &as;
    }
};

/// The pass, after the combine's draw (its render pass still open): the mask's AO and sun shadow from this frame's rays.
/// The AO's quality step (RX_VK_RT_AO_QUALITY over the Ray-traced ambient occlusion row's, vk_menu.h opts.rt_ao, read every
/// frame): 0 Off (the game's own SSAO), 1 Low, 2 Medium, 3 High, 4 Ultra. With RX_VK_RT turning the AO on and the row at Off:
/// Ultra
int ao_quality_of(const Tune& t) {
    if (t.ao_quality >= 0) return std::clamp((int)(t.ao_quality + 0.5f), 0, 4);
    static const bool env_bits = getenv("RX_VK_RT") != nullptr;
    return opts.rt_ao > 0 ? std::clamp(opts.rt_ao, 1, 4) : env_bits ? 4 : 0;
}
const char* const kQualityName[5] = {"Off", "Low", "Medium", "High", "Ultra"};

/// early: the AO alone, before the combine's draw, into the game's SSAO image (RX_VK_RT_AO_INTO_SSAO), with its own images
/// and history; the pass after the combine then leaves the mask's r to the game, which has the AO from that image
void run_pass(VkCommandBuffer cmd, const DrawTargets& at, bool sun, bool early) {
    State& k = st();
    State::Part& P = k.parts[early ? 1 : 0];
    const uint64_t now = texture_frame_no();
    if (P.pass_frame == now) return;   // (once a frame: the first combine is the scene's)
    static Tune base;
    static const char* const tune_path = getenv("RX_VK_RT_TUNE");
    // (ours, rt_look.h: the look rows are the lowest layer, over #727's own values and under the switches and the tune file; a row at its default adds nothing, so the values are #727's)
    static look::MaskValues look_seen;
    const look::MaskValues lv = look::mask_values(opts.rt_look);
    if (!k.tune_read || memcmp(&lv, &look_seen, sizeof lv) != 0) {
        look_seen = lv, base = Tune{};
        if (lv.ao_strength >= 0.0f) base.ao_strength = lv.ao_strength;
        if (lv.sun_soft >= 0.0f) base.sun_soft = lv.sun_soft;
        if (lv.filter >= 0.0f) base.filter = lv.filter, base.history = lv.history;
        tune_env(base), k.tune = base, k.tune_read = true, k.tune_frame = 0;
    }
    if (tune_path && *tune_path && now - k.tune_frame >= 20) k.tune = base, tune_file(k.tune, tune_path), k.tune_frame = now;
    const Tune& t = k.tune;
    if (const char* v = view_name(kViewPartMask)) k.tune.debug = debug_of(v);   // (the Ray tracing: view row, rt_views.h)
    if (hidden(mode(), opts.rt_shown)) {   // (the game's own mask: nothing written. The top level is still built, so showing the rays again is at once;
        // the history is not read on the frame it comes back (pass_frame is old), and the sun gate takes it as a camera cut)
        static uint64_t kept_frame = 0;
        if (kept_frame == now) return;
        kept_frame = now, k.sun_eye[0] = 1e30f;
        end_pass(cmd);
        scene_tlas(cmd);
        descriptors_disturbed();
        return;
    }
    int bits = (t.bits >= 0 ? (int)t.bits : mode()) & (sun && k.view.sun_known ? kAO | kShadow : kAO);
    const int quality = ao_quality_of(t);
    if (quality <= 0) bits &= ~kAO;   // (Off: the game's own SSAO, which then is not left out: mask_ssao_stand_in)
    // (the AO into the game's SSAO image: before the combine, where this frame's SSAO dispatches were seen; after it, the
    // AO is left out once it went there this frame. Not with a debug picture, which shows the pass's own values)
    const bool into = t.ao_into_ssao >= 0.5f && !t.debug;
    if (early) {
        bits = into && k.ssao && k.ssao_seen == now ? bits & kAO : 0;
        if (!bits) return;
    } else if (into && k.ssao_written == now) {
        bits &= ~kAO;
    }
    const bool forced = t.force[0] >= 0 || t.force[1] >= 0 || t.force[2] >= 0 || t.force[3] >= 0;
    if (!bits && !t.debug && !forced) return;
    Texture* mask = at.color[0];
    if (!at.n || !mask || !mask->image || mask->format != VK_FORMAT_R8G8B8A8_UNORM || !(mask->usage & VK_IMAGE_USAGE_STORAGE_BIT))
        return not_now("the mask is not an RGBA8 image a compute pass can store into");
    const View& v = k.view;
    if (!v.valid || v.frame != now || !v.depth || !v.depth->image || k.depth_gen != texture_destroy_generation())
        return not_now("no view of this frame");
    const uint32_t level = at.color_level[0], layer = at.color_layer[0];
    const uint32_t w = std::max(1u, mask->width >> level), h = std::max(1u, mask->height >> level);
    if (w != v.width || h != v.height) return not_now("the mask is not the scene's size");
    // (the AO's quality steps: Ultra the rays as tuned at the scene's size; High half of them; Medium and Low as those at half
    // the scene's size each way, a quarter of the texels: the early pass alone, whose result goes into the game's SSAO image,
    // itself half the scene's size. After the combine, which writes the mask at its size, Medium has High's half rays too)
    const uint32_t scale = early && (bits & kAO) && quality <= 2 ? 2 : 1;
    const uint32_t pw = (w + scale - 1) / scale, ph = (h + scale - 1) / scale;
    const bool half_rays = (bits & kAO) && (quality == 1 || quality == 3 || (quality == 2 && scale == 1));
    const float ao_rays = half_rays ? std::max(1.0f, std::floor(t.ao_rays * 0.5f)) : t.ao_rays;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return not_now("no push descriptors");
    if (!make_pipes()) return not_now("its pipelines were not made");
    end_pass(cmd);   // (everything below is outside a render pass)
    if (!make_views(v.depth, mask, level, layer)) return not_now("no view of the depth or the mask");
    bool fresh = false;
    if (!make_image(cmd, P.cur, VK_FORMAT_R16G16B16A16_SFLOAT, pw, ph, &fresh) ||
        !make_image(cmd, P.nrm, VK_FORMAT_R16G16_SFLOAT, pw, ph, &fresh) ||
        !make_image(cmd, P.hist[0], VK_FORMAT_R16G16B16A16_SFLOAT, pw, ph, &fresh) ||
        !make_image(cmd, P.hist[1], VK_FORMAT_R16G16B16A16_SFLOAT, pw, ph, &fresh) ||
        !make_image(cmd, P.tmp[0], VK_FORMAT_R16G16B16A16_SFLOAT, pw, ph, &fresh) ||
        !make_image(cmd, P.tmp[1], VK_FORMAT_R16G16B16A16_SFLOAT, pw, ph, &fresh))
        return not_now("no memory for its images");
    // (the top level, when the scene part has one this frame: its builds are recorded here, before the rays)
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    if (t.march < 0.5f && scene_supported()) {
        tlas = scene_tlas(cmd);
        if (tlas && !make_rq_pipe()) tlas = VK_NULL_HANDLE;
    }
    // (the instances' materials, for a cutout's coverage: scene's records; before there are any, records of our own that
    // say it covers whole)
    VkDeviceSize materials_bytes = 0;
    VkBuffer materials = tlas ? scene_materials(&materials_bytes) : VK_NULL_HANDLE;
    if (tlas && (!materials || materials_bytes < 16)) {
        if (!k.no_materials.buffer && create_buffer_cached(4096 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, k.no_materials.buffer,
                                                           k.no_materials.memory, &k.no_materials.map)) {
            for (int i = 0; i < 4096 * 4; i++) ((float*)k.no_materials.map)[i] = 1.0f;
            flush_mapped(k.no_materials.memory, 4096 * 16);
        }
        materials = k.no_materials.buffer, materials_bytes = 4096 * 16;
        if (!materials) tlas = VK_NULL_HANDLE;
    }
    const bool cutouts = tlas && t.cutout >= 0.5f && materials != k.no_materials.buffer;
    const int traced = tlas ? 1 : 0;
    const bool same = traced == P.traced && pw == P.width;
    if (!same || bits != P.bits || ((bits & kAO) && quality != P.quality)) {
        char q_text[64] = "";
        if (bits & kAO) snprintf(q_text, sizeof q_text, " (AO %s: %g rays)", kQualityName[quality], ao_rays);
        logf("vk: rt mask: %ux%u, %s%s%s%s%s", pw, ph, bits & kAO ? "ambient occlusion " : "", bits & kShadow ? "sun shadows " : "",
             traced ? "traced against the scene's top level" : "marched against the depth buffer (no top level)",
             early ? ", before the combine into the game's SSAO image" : "", q_text);
        P.traced = traced, P.bits = bits;
    }
    P.quality = quality, P.width = pw;
    const bool history = !fresh && same && P.pass_frame && now - P.pass_frame <= 2 && t.history >= 1.5f;
    P.pass_frame = now, k.passes++, k.reason = nullptr;

    State::Upload& up = k.uploads[k.upload_at];
    k.upload_at = (k.upload_at + 1) % (int)(sizeof k.uploads / sizeof k.uploads[0]);
    if (!up.buffer && !create_buffer_cached(sizeof(Params), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, up.buffer, up.memory, &up.map))
        return up = {}, not_now("no memory for its parameters");
    Params& q = *(Params*)up.map;
    std::memcpy(q.inv_view_proj, v.inv_view_proj, 64), std::memcpy(q.view_proj, v.view_proj, 64);
    std::memcpy(q.prev_view_proj, v.prev_view_proj, 64);
    for (int i = 0; i < 3; i++) q.eye[i] = v.eye[i], q.sun[i] = v.sun[i];
    q.eye[3] = std::max(t.ao_march_radius, 0.01f), q.sun[3] = v.sun_known ? 1.0f : 0.0f;
    if (t.sun_tilt != 0 || t.sun_turn != 0) {   // (a test: the sun's direction raised and turned about the vertical, degrees)
        const float len = std::hypot(v.sun[0], v.sun[2]);
        const float el = std::atan2(v.sun[1], len) + t.sun_tilt * 0.01745329f, az = std::atan2(v.sun[2], v.sun[0]) + t.sun_turn * 0.01745329f;
        q.sun[0] = std::cos(el) * std::cos(az), q.sun[1] = std::sin(el), q.sun[2] = std::cos(el) * std::sin(az);
    }
    q.depth_ab[0] = v.proj[10], q.depth_ab[1] = v.proj[11], q.depth_ab[2] = 1.0f / (float)pw, q.depth_ab[3] = 1.0f / (float)ph;
    // (a debug picture shows both, whatever the bits)
    const int flags = (t.debug ? kAO | kShadow : bits) | (history ? 4 : 0) | (traced ? 8 : 0) | (((int)t.hybrid & 1) ? 16 : 0) |
                      (((int)t.hybrid & 2) ? 32 : 0) | (cutouts ? 64 : 0) | (t.ao_quarter >= 0.5f ? 128 : 0);
    q.size_frame[0] = (int32_t)pw, q.size_frame[1] = (int32_t)ph, q.size_frame[2] = (int32_t)(k.passes & 0xffff), q.size_frame[3] = flags;
    q.ao[0] = std::max(t.ao_radius, 0.01f), q.ao[1] = t.ao_strength, q.ao[2] = std::max(t.ao_power, 0.01f), q.ao[3] = ao_rays;
    q.ao2[0] = std::max(t.ao_falloff, 0.0f), q.ao2[1] = t.bias, q.ao2[2] = t.ao_steps, q.ao2[3] = t.ao_thickness;
    q.shadow[0] = t.sun_soft * 0.01745329f, q.shadow[1] = t.shadow_dist, q.shadow[2] = t.shadow_rays, q.shadow[3] = t.shadow_bias;
    q.shadow2[0] = t.contact, q.shadow2[1] = t.contact_steps, q.shadow2[2] = t.contact_thickness, q.shadow2[3] = t.shadow_slope;
    q.temporal[0] = t.history, q.temporal[1] = t.history_tol, q.temporal[2] = t.clamp, q.temporal[3] = t.filter;
    std::memcpy(q.force, t.force, sizeof q.force);
    q.mode[0] = t.debug, q.mode[1] = (int)(std::clamp(t.cutout_cover, 0.0f, 8.0f) * 256.0f), q.mode[2] = ((int)t.ao_mask & 0xff) | (((int)t.shadow_mask & 0xff) << 8), q.mode[3] = 0;
    int chan[4];
    channels_default(bits, traced != 0, t.sun_keep != 0, chan);
    for (int i = 0; i < 4; i++) q.chan[i] = t.chan[i] >= 0 ? t.chan[i] : chan[i];
    q.extra2[0] = std::max(t.leaf_min, 0.0f), q.extra2[1] = std::max(t.leaf_min_far, 0.0f), q.extra2[2] = std::max(t.sun_gate_far, 1.0f), q.extra2[3] = std::max(t.sun_fade, 0.0f);
    q.extra3[0] = scene_alpha() ? alphax::blocker_near() : 0.0f,   // (ours, not #727's: R, rt_ao_trace.comp's sun_drop)
                  q.extra3[1] = 0, q.extra3[2] = std::max(t.ao_contact, 0.0f), q.extra3[3] = static_cast<float>(scale);
    q.extra[0] = t.lift, q.extra[1] = t.ao_march_weight, q.extra[2] = std::max(t.ao_far, 1.0f), q.extra[3] = t.back;
    flush_mapped(up.memory, sizeof(Params));

    // (the sun gate: a safety net. The frame's sunlight as the game's mask has it and as this pass would write it, summed by
    // rt_ao_apply.comp; far under the game's, something in the top level stands between the ground and the sun that is not
    // in the world (Lake Hylia once: 4 % kept), far over it the top level lacks the world: the game's own values stay then)
    if (!k.sums.buffer && !create_buffer_cached(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                k.sums.buffer, k.sums.memory, &k.sums.map))
        return k.sums = {}, not_now("no memory for its sums");
    if (bits & kShadow) {
        invalidate_mapped(k.sums.memory, 16);
        uint32_t sum[4];
        std::memcpy(sum, k.sums.map, sizeof sum);   // (the last frame's that finished: the GPU may be a frame behind)
        // (not on a frame where the camera cut, a teleport or a scene change: the sums are another view's)
        const float moved = std::abs(v.eye[0] - k.sun_eye[0]) + std::abs(v.eye[1] - k.sun_eye[1]) + std::abs(v.eye[2] - k.sun_eye[2]);
        const float turned = v.view_mat[8] * k.sun_dir[0] + v.view_mat[9] * k.sun_dir[1] + v.view_mat[10] * k.sun_dir[2];
        const bool cut = moved > 2.0f || turned < 0.9f;
        for (int i = 0; i < 3; i++) k.sun_eye[i] = v.eye[i], k.sun_dir[i] = v.view_mat[8 + i];
        if (cut) k.sun_past = 0;
        // (enough texels, and enough sunlight in the game's own picture for a share of it to mean something: over 5 % of
        // the picture lit. Inside Hyrule Field's tunnel the game lights 1.5 % of it, a rock face far outside the mouth, the
        // rays 0.6 %: "41 % kept" there was one hundredth of the picture, and no reason to take the traced shadow out)
        if (!cut && sum[2] > 1000 && (float)sum[0] > 0.05f * 255.0f * (float)sum[2]) {
            const float kept = std::min((float)sum[1] / (float)sum[0], 1.5f);
            k.sun_kept += (kept - k.sun_kept) * 0.1f;
        } else if (!cut && sum[2] > 1000 && (float)sum[1] - (float)sum[0] > 0.05f * 255.0f * (float)sum[2]) {
            // (the game shows next to no sunlight and the rays would light over a twentieth of the picture more: inside the
            // Temple of Time the game's mask keeps the sun out wholly and the rays, with no roof over the hall in the top
            // level, lit 40 % of it and the floor burnt white. Read as far over the game's sunlight: the game's values stay)
            k.sun_kept += (1.5f - k.sun_kept) * 0.1f;
        } else if (!cut && sum[2] > 1000) {
            // (next to no sunlight in either, and they agree within a twentieth of the picture: nothing against the traced
            // shadow, so a gate that closed on the way in, the Temple of Time's hall before its vault was in the top level,
            // opens again; Hyrule Field's tunnel reads so too)
            k.sun_kept += (1.0f - k.sun_kept) * 0.1f;
        }
        // (two thresholds and a state between them, so the shadow cannot flip back and forth at one: off under the first, on
        // again only over the second; and the change itself is blended over ten frames, not a pop)
        const float lo = t.sun_gate[0], hi = std::max(t.sun_gate[1], lo + 0.01f);
        const bool was = k.sun_on;
        // (and the other side: well over the game's sunlight kept, the rays leave lit what the game shadows, casters they do
        // not have. Off over the gate's fourth number (1.25), on again under its third (1.15))
        const float top_on = t.sun_gate[2], top_off = std::max(t.sun_gate[3], top_on + 0.01f);
        // (and only after eight frames in a row past a threshold: a frame's spike at a tune change does not flip it)
        const bool want = lo <= 0 ? true : k.sun_kept < lo || k.sun_kept > top_off ? false
                                         : k.sun_kept > hi && k.sun_kept < top_on ? true : k.sun_on;
        k.sun_past = want != k.sun_on ? k.sun_past + 1 : 0;
        if (k.sun_past >= 8 || lo <= 0) k.sun_on = want, k.sun_past = 0;
        k.sun_gate = std::clamp(k.sun_gate + (k.sun_on ? 0.1f : -0.1f), 0.0f, 1.0f);
        // (logged with the place: when it changes side, and every 120 frames with RX_VK_RT_SUN_LOG)
        const bool low = t.sun_log >= 0.5f && now - k.sun_told_frame >= 120;
        if (was != k.sun_on || k.sun_told < 0 || low) {
            logf("vk: rt mask: the traced sun keeps %.0f %% of the game's sunlight here (eye %.1f %.1f %.1f, looking %.2f %.2f %.2f): %s "
                 "(this frame: %u texels, the game's sun %.1f %% of them, the traced %.1f %%%s; towards the sun %.3f %.3f %.3f)",
                 k.sun_kept * 100.0f, v.eye[0], v.eye[1], v.eye[2], -v.view_mat[8], -v.view_mat[9], -v.view_mat[10],
                 k.sun_on ? "written" : "not written, the game's own shadow stays", sum[2],
                 sum[2] ? sum[0] / 2.55f / (float)sum[2] : 0.0f, sum[2] ? sum[1] / 2.55f / (float)sum[2] : 0.0f, cut ? ", a cut" : "", v.sun[0], v.sun[1], v.sun[2]);
            k.sun_told = k.sun_on ? 2 : 0, k.sun_told_frame = now;
        }
        vkCmdFillBuffer(cmd, k.sums.buffer, 0, 16, 0);
    }
    q.mode[3] = (int)(k.sun_gate * 256.0f + 0.5f);
    flush_mapped(up.memory, sizeof(Params));
    const uint32_t gx = (pw + 7) / 8, gy = (ph + 7) / 8;
    const int nxt = P.hist_at ^ 1;
    full_barrier(cmd, "rt mask");   // (after the combine's write of the mask, the pre-pass's of the depth, the top level's builds)
    if (dump_on() && !early) dump_image(cmd, mask, level, layer, "rt-mask before");
    {   // (this frame's rays)
        GprofSpan span(cmd, "rt mask: rays");   // (RX_VK_PASS_TIMING: each of the three stages its own span)
        const Pipe& p = traced ? k.trace_rq : k.trace;
        Bind b;
        b.params(up.buffer), b.sampled(k.depth_view), b.stored(P.cur.view), b.stored(P.nrm.view);
        if (traced) b.scene(tlas), b.stored_buffer(materials, materials_bytes);
        if (traced && scene_alpha()) b.alpha(hit::table(), hit::bits());
        if (traced && p.textures) b.exact(alphax::table());
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, b.n, b.w);
        if (traced && p.textures) alphax::bind_textures(cmd, p.layout);
        vkCmdDispatch(cmd, gx, gy, 1);
    }
    if (traced) who::run(cmd, up.buffer, k.depth_view, tlas, pw, ph);   // (ours, not #727's: the sun probes, vk_rt_scene_who.h: this ray's answer at a few points, told)
    full_barrier(cmd, "rt mask");
    {   // (joined with the frames before)
        GprofSpan span(cmd, "rt mask: history");
        Bind b;
        b.params(up.buffer), b.sampled(k.depth_view), b.sampled(P.cur.view), b.sampled(P.hist[P.hist_at].view);
        b.stored(P.hist[nxt].view);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.temporal.pipe);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.temporal.layout, 0, b.n, b.w);
        vkCmdDispatch(cmd, gx, gy, 1);
    }
    P.hist_at = nxt;
    {   // (smoothed, step by step; the last step writes the mask)
        GprofSpan span(cmd, "rt mask: filter and write");
        const int steps = std::clamp((int)t.filter, 0, 4);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.apply.pipe);
        for (int i = 0; i < std::max(steps, 1); i++) {
            full_barrier(cmd, "rt mask");
            Bind b;
            b.params(up.buffer), b.sampled(i == 0 ? P.hist[nxt].view : P.tmp[(i - 1) & 1].view), b.sampled(P.nrm.view);
            b.stored(P.tmp[i & 1].view), b.stored(k.mask_view), b.sampled(P.cur.view);
            b.stored_buffer(k.sums.buffer, 16);
            const int32_t pc[2] = {steps ? 1 << i : 0, i == std::max(steps, 1) - 1 && !early ? 1 : 0};
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.apply.layout, 0, b.n, b.w);
            vkCmdPushConstants(cmd, k.apply.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vkCmdDispatch(cmd, gx, gy, 1);
        }
    }
    if (early) {   // (the filtered AO into the game's SSAO image, half the scene's size: rt_ao_ssao.comp)
        GprofSpan span(cmd, "rt mask: into the SSAO image");
        full_barrier(cmd, "rt mask");
        const uint32_t sw = std::max(1u, k.ssao->width >> k.ssao_level), sh = std::max(1u, k.ssao->height >> k.ssao_level);
        if (make_ssao_view()) {
            Bind b;
            b.params(up.buffer), b.sampled(P.tmp[(std::max(std::clamp((int)t.filter, 0, 4), 1) - 1) & 1].view), b.stored(k.ssao_view);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.ssao_write.pipe);
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, k.ssao_write.layout, 0, b.n, b.w);
            vkCmdDispatch(cmd, (sw + 7) / 8, (sh + 7) / 8, 1);
            texture_written(k.ssao, "rt mask: the AO into the game's SSAO image");
            k.ssao_written = now, k.ssao_written_image = k.ssao->image;
        } else {
            not_now("no view of the game's SSAO image");
        }
    }
    // (what bind_descriptors remembers pushing is not what is bound now: the next dispatch pushes all again; mask_stabilize)
    descriptors_disturbed();
    full_barrier(cmd, "rt mask");   // (before the lighting draws sample the mask)
    if (dump_on() && !early) dump_image(cmd, mask, level, layer, "rt-mask after");
}

} // namespace

const View& view() { return st().view; }

/// The scene's camera, from a draw into the scene's colour and depth targets (vk_temporal.cpp's temporal_note_scene_draw, its
/// checks): the vertex stage's uniform buffer 3 (NVN's binding 0) holds the view at 0 (3 x 4), the view-projection at 0x30,
/// the projection at 0x70 (its w row 0 0 -1 0), the target's size at 0x120. The largest such target of a frame is the scene;
/// the depth pre-pass draws into it first (colour bound, not written), so the view is this frame's before the mask is made
void mask_note_draw(const NvnState& s, const Program& p, const DrawArgs&, const DrawTargets& at) {
    if (probe_every() && probe_frame()) probe_draw(s, p, at);
    if (!at.n || !at.color[0] || !at.depth || at.color_format[0] != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || at.width < 64) return;
    State& k = st();
    const uint64_t now = texture_frame_no();
    const uint64_t area = static_cast<uint64_t>(at.width) * at.height;
    {   // (ours: the draws a frame by target size, and the gate that keeps a target with no world from becoming the scene)
        if (k.size_frame != now) {
            for (State::SizeCount& c : k.size_counts) c.prev_n = k.size_frame + 1 == now ? c.now_n : 0, c.now_n = 0;
            k.size_frame = now;
        }
        State::SizeCount* mine = nullptr;
        for (State::SizeCount& c : k.size_counts)
            if (c.area == area) mine = &c;
        if (!mine)
            for (State::SizeCount& c : k.size_counts)
                if (!c.area || (!c.now_n && !c.prev_n)) {
                    c = State::SizeCount{};
                    c.area = area, mine = &c;
                    break;
                }
        if (mine) mine->now_n++;
        if (k.view.valid && now <= k.view.frame + 120) {
            const uint64_t est = static_cast<uint64_t>(k.view.width) * k.view.height;
            if (area != est) {
                uint32_t mine_prev = 0, est_prev = 0;
                for (const State::SizeCount& c : k.size_counts) {
                    if (c.area == area) mine_prev = c.prev_n;
                    if (c.area == est) est_prev = c.prev_n;
                }
                if (!(mine_prev >= 64 && est_prev < 16)) {
                    if (k.size_refused++ % 600 == 0)
                        logf("vk: rt: a scene-formatted target of %ux%u (%u draws the frame before) is not taken as the scene while the established one, %ux%u, is drawn into (%u draws the frame before): it needs 64 draws and the established scene under 16; %llu such draws refused so far",
                             at.width, at.height, mine_prev, k.view.width, k.view.height, est_prev, static_cast<unsigned long long>(k.size_refused));
                    return;
                }
            }
        }
    }
    if (k.big_area > 0 && k.view.valid && now > k.view.frame + 120) k.big_area = 0;   // (no main scene for two seconds: the scene became smaller (a lower resolution): the largest is told again)
    if (k.big_area > 0 && area * 4 <= k.big_area) return;   // (ours: the game's small scene is no view: the mode's images and passes follow the main scene's, which the small one drawn before it in a frame had taken away, the guides' images made again by turns)
    if (k.view.valid && k.view.frame == now && (uint64_t)at.width * at.height <= (uint64_t)k.view.width * k.view.height) return;
    const nvn_p_bind_buf& cam = s.ubo[0][0];
    if (!cam.addr || cam.size < 0x230) return;
    float c[0x130 / 4];
    // (ub_read, not memory_read_as_submitted: guest memory with the stream's uniform updates over it, what the draw itself
    // reads. Without them the block was the frame before's while the camera moved: scene's debug picture had 13 % of its
    // primary rays stop short of the raster surface with this view, 0.9 % with a camera read so (docs/ray-tracing.md))
    if (!ub_read(cam.addr, c, sizeof c)) return;
    if (c[0x120 / 4] != (float)at.width || c[0x124 / 4] != (float)at.height || c[0xa0 / 4] != 0.0f || c[0xa4 / 4] != 0.0f ||
        c[0xa8 / 4] != -1.0f || c[0xac / 4] != 0.0f)
        return;
    const float* vp = c + 0x30 / 4;
    const float* proj = c + 0x70 / 4;
    double ivp[16], ip[16], cam_to_world[16];
    if (!inverse(vp, ivp) || !inverse(proj, ip)) return;
    // (the view: inverse(projection) * view-projection, which the block's first 3 x 4 also holds; its inverse's last column
    // is the eye)
    float view_m[16];
    for (int r = 0; r < 4; r++)
        for (int col = 0; col < 4; col++) {
            double sum = 0;
            for (int i = 0; i < 4; i++) sum += ip[r * 4 + i] * (double)vp[i * 4 + col];
            view_m[r * 4 + col] = (float)sum;
        }
    if (!inverse(view_m, cam_to_world)) return;
    // (the sun: the block holds the cascades' matrices from 0x3040, view space to a cascade's texture, orthographic (w row
    // 0 0 0 1). Their depth row grows away from the light, so towards the sun is minus that row, turned back to the world by
    // the view's rotation. Kokiri Forest: (-0.2836, 0.7745, 0.5654), the same as minus the light's direction the mask's
    // combine reads from its fragment buffer 4 at 0x170 (mask_note_draw below takes that one when the combine is drawn))
    float sun[3]{};
    bool sun_known = false;
    if (cam.size >= 0x3080) {
        float m[16];
        if (ub_read(cam.addr + 0x3040, m, sizeof m) && m[12] == 0.0f && m[13] == 0.0f && m[14] == 0.0f &&
            m[15] == 1.0f) {
            const double len = std::sqrt((double)m[8] * m[8] + (double)m[9] * m[9] + (double)m[10] * m[10]);
            if (len > 1e-9 && std::isfinite(len)) {
                for (int i = 0; i < 3; i++)   // (view to world: the rotation's transpose)
                    sun[i] = (float)(-(view_m[0 * 4 + i] * m[8] + view_m[1 * 4 + i] * m[9] + view_m[2 * 4 + i] * m[10]) / len);
                const double l2 = std::sqrt((double)sun[0] * sun[0] + (double)sun[1] * sun[1] + (double)sun[2] * sun[2]);
                if (l2 > 0.5 && l2 < 2.0) {
                    for (float& x : sun) x = (float)(x / l2);
                    sun_known = true;
                }
            }
        }
    }
    std::lock_guard lk(k.mu);
    View& v = k.view;
    // (a new frame: the one before's view-projection is the last one kept, when it was the frame before's or near it)
    if (v.valid && v.frame != now) {
        std::memcpy(k.last_vp, v.view_proj, sizeof k.last_vp);
        k.last_jitter[0] = v.jitter[0], k.last_jitter[1] = v.jitter[1];
        k.last_frame = v.frame, k.have_last = true;
    }
    std::memcpy(v.view_proj, vp, sizeof v.view_proj);
    std::memcpy(v.proj, proj, sizeof v.proj);
    std::memcpy(v.view_mat, view_m, sizeof v.view_mat);
    for (int i = 0; i < 16; i++) v.inv_view_proj[i] = (float)ivp[i];
    // (the offset sead's projection gave the frustum, in its third column: vk_temporal.cpp's Camera::jitter)
    v.jitter[0] = -proj[2], v.jitter[1] = -proj[6];
    const bool near_frame = k.have_last && now - k.last_frame <= 2;
    std::memcpy(v.prev_view_proj, near_frame ? k.last_vp : v.view_proj, sizeof v.prev_view_proj);
    v.prev_jitter[0] = near_frame ? k.last_jitter[0] : v.jitter[0], v.prev_jitter[1] = near_frame ? k.last_jitter[1] : v.jitter[1];
    for (int i = 0; i < 3; i++) v.eye[i] = (float)cam_to_world[i * 4 + 3];
    {   // (OpenGL's projection: P[2][2] = -(f + n) / (f - n), P[2][3] = -2fn / (f - n))
        const float n = proj[11] / (proj[10] - 1.0f);
        v.near_z = std::isfinite(n) && n > 0.0f ? n : 0.0f;
    }
    if (sun_known) std::memcpy(v.sun, sun, sizeof v.sun), v.sun_known = true;   // (else the last one known stays)
    v.depth = at.depth, v.width = at.width, v.height = at.height, v.frame = now, v.valid = true;
    k.big_area = std::max(k.big_area, area);
    k.depth_gen = texture_destroy_generation();
    if (!k.told || (probe_every() && probe_frame())) {
        k.told = true;
        logf("vk: rt: the scene's view %ux%u, eye %.2f %.2f %.2f, near %.3f, jitter %+.5f %+.5f, sun %.4f %.4f %.4f%s (program "
             "%016llx)", v.width, v.height, v.eye[0], v.eye[1], v.eye[2], v.near_z, v.jitter[0], v.jitter[1], v.sun[0], v.sun[1],
             v.sun[2], v.sun_known ? "" : " (not known)", (unsigned long long)p.key);
    }
}

/// The draw that completes the light mask. Kokiri Forest's is d8180bd8c6ecc77b; Hyrule Field's and the interiors' are other
/// programs (another set of shadow maps, the same output), so it is known by what it does, not by its key: a draw into an
/// RGBA8 target of the scene's size that writes r (the SSAO: nothing else writes it) with the mask's MIN blend
void mask_after_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs&, const DrawTargets& at) {
    show_after_draw(cmd, p, at);   // (the Ray tracing: view row's own pictures, vk_rt_show.cpp)
    if (at.n < 1|| at.color_format[0] != VK_FORMAT_R8G8B8A8_UNORM || !(s.chmask.mask & 1) || s.blend[0].eq_rgb != kBlendMin) return;
    State& k = st();
    if (!k.view.valid || at.width != k.view.width || at.height != k.view.height) return;
    if (p.key != k.combine) {
        logf("vk: rt mask: the mask's combine is program %016llx (write mask %#x, %ux%u)", (unsigned long long)p.key,
             s.chmask.mask & 0xf, at.width, at.height);
        k.combine = p.key;
    }
    // (the sun's shadow only where the game's mask has one: the combine writes g, the cascades. Inside the Deku Tree it
    // writes r alone: no sun there, and the scene block's cascade matrices are the last area's)
    k.view.sun_shadows = (s.chmask.mask & 2) != 0;
    show_note_mask(at, k.depth_gen);   // (the Ray tracing: view row's own pictures, vk_rt_show.cpp)
    k.pt_mask_tex = at.color[0], k.pt_mask_level = at.color_level[0], k.pt_mask_layer = at.color_layer[0], k.pt_mask_frame = texture_frame_no();   // (ours, not #727's: the path-traced mode reads the mask's red, the game's own ambient occlusion, at its pixels)
    run_pass(cmd, at, k.view.sun_shadows, false);
}
/// The same draw, before it is recorded: the AO into the game's SSAO image, which the combine is about to sample
/// (RX_VK_RT_AO_INTO_SSAO; only where this frame's SSAO was seen, mask_ssao_stand_in)
void mask_before_draw(VkCommandBuffer cmd, const NvnState& s, const Program&, const DrawArgs&, const DrawTargets& at) {
    if (at.n < 1 || at.color_format[0] != VK_FORMAT_R8G8B8A8_UNORM || !(s.chmask.mask & 1) || s.blend[0].eq_rgb != kBlendMin) return;
    State& k = st();
    if (!k.view.valid || at.width != k.view.width || at.height != k.view.height) return;
    k.combine_frame = texture_frame_no();
    if (!k.ssao || k.ssao_seen != k.combine_frame) return;
    run_pass(cmd, at, false, true);
}
/// The game's SSAO, by what it does: a compute dispatch before this frame's combine that writes one R8 storage image
/// half the scene's size each way. OoT's: a generate and four blurs, ping-ponging two
/// images (171c34b219c9c1a5, de8569e5db7cab73, bf75a6300919b337 in Kokiri); the last one's image is what the combine
/// samples. Each is noted (its image the SSAO's); left out (true) from the frame after the AO first went into that image,
/// so a place's first frame still has the game's SSAO, and a frame where the AO did not run has the last one it wrote
bool mask_ssao_stand_in(uint64_t key, Texture* out, uint32_t level, uint32_t layer) {
    if (!(mode() & kAO) || !out || !out->image || out->format != VK_FORMAT_R8_UNORM || !(out->usage & VK_IMAGE_USAGE_STORAGE_BIT))
        return false;
    State& k = st();
    if (k.tune.ao_into_ssao < 0.5f || k.tune.debug) return false;
    if (hidden(mode(), opts.rt_shown)) return false;   // (the Ray tracing: show row Off: the game's own SSAO runs, as with the AO row off)
    const uint64_t now = texture_frame_no();
    if (!k.view.valid || k.combine_frame == now) return false;   // (after this frame's combine: not the SSAO it samples)
    const uint32_t w = std::max(1u, out->width >> level), h = std::max(1u, out->height >> level);
    const uint32_t hw = (k.view.width + 1) / 2, hh = (k.view.height + 1) / 2;
    if (w + 1 < hw || w > hw + 1 || h + 1 < hh || h > hh + 1) return false;
    k.ssao = out, k.ssao_level = level, k.ssao_layer = layer, k.ssao_seen = now;
    if (std::find(k.ssao_programs.begin(), k.ssao_programs.end(), key) == k.ssao_programs.end() && k.ssao_programs.size() < 64) {
        k.ssao_programs.push_back(key);
        logf("vk: rt mask: the game's SSAO: program %016llx writes the %ux%u R8 image (left out once the traced AO goes there)",
             (unsigned long long)key, w, h);
    }
    const bool out_now = k.ssao_written && now - k.ssao_written <= 2;
    if (out_now && ++k.ssao_left_out % 3000 == 1)
        logf("vk: rt mask: the game's SSAO dispatches left out: %llu so far", (unsigned long long)k.ssao_left_out);
    return out_now;
}
void mask_after_dispatch(VkCommandBuffer, const NvnState&, const Program&) {}
void mask_present() {
    free_dead();
    if (changed(opts.rt_shown)) logf("vk: rt: shown %s", opts.rt_shown ? "on" : "off");
    views_present();   // (the Ray tracing: view row, rt_views.h)
}

} // namespace mkwvk::rt

namespace mkwvk::rt {
/// (ours, not #727's) The light mask of this frame (the combine's target: R the game's ambient occlusion), for the path-traced mode's pass at the fog's composite; false: the combine has not drawn this frame
bool mask_target(Texture** tex, uint32_t* level, uint32_t* layer) {
    State& k = st();
    if (!k.pt_mask_tex || k.pt_mask_frame != texture_frame_no()) return false;
    *tex = k.pt_mask_tex, *level = k.pt_mask_level, *layer = k.pt_mask_layer;
    return true;
}
}  // namespace mkwvk::rt
