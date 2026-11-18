// Lights of our own for things the game draws as glowing but gives no lamp (vk_rt_emitters.cpp, docs/ray-tracing.md, Emitter lights): the rules, with no
// Vulkan in them, so that tests/test_rt_emitters.py builds and runs them without the game (tests/test_rt_emitters.cpp).
//
// The lantern bulbs. The game's lanterns are drawn as a small blended ball (80 triangles, radius 5 cm) by an unlit program (program 38cdd9d8563b16eb of
// the census; read from its SPIR-V: the fragment stage stores the four words c3[12..15] of the draw's constant block 3 as the colour and the alpha, the
// vertex stage places the ball with the object block's matrix c4[0..11] alone and does NOT add the block's words 16 to 18, the origin the lit programs'
// vertex stages add). The blend is source alpha / one minus source alpha: what the player sees is rgb * alpha over the scene, in a target that holds more
// than 1. rgb is the game's own strength of that lantern at this time of day (the same ball is 6.7 at the Market's gate by night and 0.16 by day), its hue is
// that of the game's lantern lamps (1 : 0.477 : 0.153), and its magnitude of the same order as theirs (16.5 for the Market's wall lanterns' spots, bulbs
// 13.8 to 27 nearby). Only some lanterns have a lamp in the game's list ("most lanterns have no real light attached"): a bulb with no game lamp within
// kLampMatch is given one. The rule is not tied to the program: any unlit program whose colour is its draw's words alone (nothing from a texture, a
// vertex or a pixel), drawn blended into the scene's colour, as a small indexed mesh, is a bulb.
//
// The light made of it: a sphere record (type 2) in the game's units, marked as ours.
//   weight   w = 1 for a blend with source factor one, alpha for source alpha (a blend we do not know has none: the draw is no bulb)
//   colour   C = rgb * w   (a lamp's colour is an irradiance at the sphere's radius, the game's own lanterns' records are of the size the bulbs show
//                                  with no factor: kRadianceToLight, pi, would make them 3 times the game's)
//   radius   R = kBulbRadius (15 cm: the game's gate lamps are 10 cm), larger where C would pass colour_max: R = kBulbRadius * sqrt(Cmax / colour_max) and
//            C = colour_max * C / Cmax, which keeps the far field C * R^2
//   range    = clamp(R * sqrt(Cmax / cutoff), 2 R, range_max)   (where the window cuts the light off: the sphere's irradiance C R^2 / d^2 has fallen to cutoff)
// What the game does not give, chosen here and switchable: the radius (RX_VK_RT_BULB_RADIUS, 0.15 m), cutoff
// (RX_VK_RT_EMITTER_CUTOFF, 0.02 of a unit lamp), range_max (RX_VK_RT_EMITTER_RANGE, 30 m), colour_max (RX_VK_RT_EMITTER_MAX, 100: the game's brightest lamp
// seen is 60), kLampMatch (0.6 m), kMinColour (0.05: a bulb dimmer than that is a lantern that is out).
//
// Where it is. The bulb's own vertices through the object block's matrix, the words 16 to 18 left out (see above). A place more than kFarMax from the
// camera is no place (some draws read a block that holds other data: a z of 2539 was seen).
//
// The list. Lights are by world place (a place within a kCell cell is one light; the latest values stand, the stronger of two draws of one frame); a light
// is held for the area, until the camera jumps more than kJump metres between two frames of the scene or kGap frames pass with no scene (a loading screen: the
// models of the next area stand at the same coordinates), or, when RX_VK_RT_EMITTER_KEEP is set, until it has not been drawn for that many frames. kCap lights at
// most (a light beyond it is counted and refused).
//
// The panes (windows). A lit glowing material the game switches by a draw word: its fragment program's emission with the lights off is a product of draw words
// and textures with no per-pixel factor (rt_emit_spirv.h: class `solid`, dependence `solid`: a tint, an intensity c5[106] that is 0 when the glow is off, a
// texture), so it is the same from every camera position. The draw's own words fold it (the Market's windows: programs 6632b6fd1c32da37, fdc8e3a0c08d599d,
// 73a306738ebf18ba, colour 1 with the texture taken as 1); the texture's mean is not known, so the radiance is `rgb * pane_share` (RX_VK_RT_PANE_SHARE, 0.5:
// chosen, not the game's). The draw's triangles, through the object block's matrix with its origin (the lit programs' vertex stages add it), give the
// surface: its area A, its centroid, and the sum of its triangles' area-weighted normals by the winding (the front face the game draws: toward the street).
// A surface whose normals mostly agree (|sum| / A >= kFlat) is a pane, an area emitter facing the normal, one-sided; else a closed object, a sphere of the same
// area. The pane's light at a point at distance d on the side it faces: E = L * A * cos(theta_e) / (d^2 + A) (inverse-square beyond a few times its size, the
// near field bounded by L; nothing behind it), L the radiance in the game's lamp units; as a record: type 200, colour L, direction the normal, quad.x the area,
// inv_radius 1 / sqrt(A / pi) (the shadow ray's stop). A closed object is a sphere of radius sqrt(A / 4 pi) and colour pi * L (radiance to a lamp's irradiance).
// The light is the surface's, not the camera's: the same every frame the draw's words give the same, and held for the area like the bulbs (the draw words
// follow the time of day: a pane whose words give 0 is dropped). The view-dependent windows (an interior seen through the pane: program edd50455bcaa915d,
// drawn only at night, instanced from storage blocks) are not made lights of: their draws give no place (docs/ray-tracing.md, Emitter lights).
//
// The glass (emitters3). A closed glowing object (a lantern's glass: the normals of its triangles cancel) is one sphere light at the centre of its bounds
// with the radius of its bounds, not at its centroid with the radius of the same area: the colour keeps the far field L A / 4 (C = L A / (4 R^2), at most
// pi L where R is the radius of the same area), so that the near field is a lantern's size. A bulb whose centre lies inside the glass's bounds is the same
// lantern: its light stands (its colour is the game's own, the glass's is a guess with the texture taken as `pane_share`), the glass is let go, and the bulb's
// ray stops outside the glass (Emitter::stop: the light sits inside its own housing, which is opaque in the scene). A flat pane's ray stops outside its
// bounds too. The shadow ray of every light of ours ends `max(radius, stop) + kEmitterShadowMargin` short of it (rt_show_policy.h emitter_stop).
//
// Which lights are made lights of the passes. Every held light that has no game lamp of its own and is not merged into another (a glass a bulb stands for) is entered in the
// world light grid (rt_light_grid.h): which lights reach a surface depends on where the surface is and never on the camera. Nothing is left out for want of a slot; a cell
// that more lights reach than it holds keeps the ones with the most irradiance at its centre (S / (d^2 + w) times the window, S the peak colour times w, w the radius
// squared or a pane's area: rt_light_grid.h irradiance() at the cell's centre).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "rt_look.h"
#include "rt_lights_policy.h"

namespace mkwvk::rt_emitters {

constexpr uint32_t kCap = 4096;            // (the most lights the list can hold; the grid's capacity, RX_VK_RT_GRID_LIGHTS (1024), is what it holds)
constexpr uint32_t kLogEvery = 600;        // (frames between status lines)
/// The flip-book flame family's fragment stage: FNV-1a over its SPIR-V words (vk_rt_emit.cpp), the same code in bc37351dfb65b070 (the stick), f3d0fe92d13a5590, dae857fbef2fae90 and 6c75c0e196223cd5 (the torch's
/// puffs): a texture array read by a flip-book layer, a colour ramp mix(in5, in4, t^2) x in12 and an opacity in4.w x t.w x in12.w x in9.x, then the fog and the lights. Another fragment stage that reads the scene
/// behind it (a2debe06673a442c, 763b8ffdf77e1b4f, a318afb9f96c6c80: refractions) is no emitter
constexpr uint64_t kFlipbookHash = 0x8a601bfcc63d8730ull;
constexpr float kSparkSize = 0.10f;         // (metres: a flip-book sprite whose quad is smaller than this on every side is a spark: a few pixels, no light)
constexpr uint32_t kFlamesTold = 24;      // (flame candidates told in full while the word is 0)
constexpr uint32_t kLogNew = 1024;        // (new lights told in full, an area's worth: the full list is RX_VK_RT_EMITTER_LIST's)
constexpr float kCell = 0.05f;             // (metres: lights within a cell of each other are one)
constexpr float kPaneCell = 0.5f;          // (metres: panes within a cell are one window: its glass and its inner layer are two draws)
constexpr float kPaneAreaMin = 0.04f;      // (square metres: a smaller surface is no window; the fairy's parts are 0.017 and below, and named)
constexpr float kPaneAreaMax = 400.0f;     // (square metres: a larger one is the world's)
constexpr uint32_t kPaneTrisMax = 1024;    // (triangles a pane's draw may have)
constexpr float kFlat = 0.6f;              // (|sum of area-weighted normals| / area at or above this: one-sided, a pane)
constexpr uint32_t kPatchesMax = 8;        // (the panes of a group a light carries, for the shadow ray of `panes=point`: the largest by area; the rest are counted and not carried)
constexpr uint32_t kPatchWords = 12;       // (a pane's words in the grid's buffer: centre and area, the half-axis u, the half-axis v, each a vec4)
constexpr uint32_t kTrisPerLight = 512;   // (the real triangles a light carries for the path mode to aim at: the largest by area; the rest are counted)
constexpr float kPaneFront = 0.05f;        // (metres: the shadow ray of `panes=point` ends this far in front of the pane's plane)
constexpr float kGlassAreaMin = 0.02f;     // (square metres: a closed glowing object smaller than this is no lantern's glass; a lantern's is 0.1 and up)
constexpr float kGlassRadiusMax = 1.5f;    // (metres: a closed object whose bounds are larger is the world's: the sphere of the same area, at its centroid)
constexpr float kGlassCell = 0.2f;         // (metres: glass within a cell is one lantern: its two layers are two draws)
constexpr float kInsideSlack = 0.05f;      // (metres: a bulb this far outside a glass's bounds is still inside its lantern)
constexpr float kPaneMin = 0.02f;          // (a pane whose radiance is under this is off)
constexpr float kLampMatch = 0.6f;         // (metres: a game lamp this near a bulb is the bulb's own light)
constexpr float kMinColour = 0.05f;        // (a bulb whose weighted colour is under this is out)
constexpr float kFarMax = 500.0f;          // (metres from the camera: a place beyond is no place)
constexpr float kBulbRadiusMax = 0.5f;     // (metres: a drawn ball larger than this is no lantern's bulb)
constexpr uint32_t kBulbTrisMax = 512;     // (triangles: a mesh larger than this is no bulb)
// (flames: unlit, textured, additive draws that test depth and do not write it; docs/ray-tracing.md, Flames)
constexpr float kFlameRadiusMin = 0.03f;   // (metres: the drawn sprite's bounds' radius: a smaller one is a spark)
constexpr float kFlameRadiusMax = 0.8f;    // (metres: a larger one is a glow, a shaft or a halo)
constexpr uint32_t kFlameTrisMax = 64;     // (triangles: a flame is a few quads; a larger mesh is not)
constexpr float kFlameCoverage = 0.3f;     // (the mean of the sprite's texture over its quad times its alpha, taken for 0.3: a guess; the folded colour takes the texture as 1, an upper bound)
constexpr float kFlameWidth = 0.5f, kFlameHeight = 1.0f;   // (the proxy's semi-axes in the bounds' radius: a flame is narrower than its quad and as tall as the quad's half diagonal)
constexpr float kFlameFollow = 0.75f;      // (metres: a flame of the same mesh this near to where one was drawn is that one, moved: the stick in Link's hand keeps its light)
// (a particle system's flames: the live particles of a draw read from the game's records, vk_rt_emit.cpp particle_places; docs/ray-tracing.md, The particle route)
constexpr uint32_t kParticleSample = 8;     // (instances of a draw read a frame: spread over its instances)
constexpr float kParticleSpread = 1.5f;     // (metres: the live particles of a draw lie within this radius of their centre: a torch, a stick's flame; a trail of sparks or a dust cloud is wider)
constexpr float kFairyReach = 0.5f;         // (metres: a particle system whose place is this near a game lamp of the fairy's type is Navi's)
constexpr uint32_t kAnchorFrames = 45;      // (a bulb drawn in fewer distinct frames than this is a particle's (an ember, a spark, a mote: its place changes, so does its key) and has no light when its draw ends; an anchored emitter (a lantern's bulb) is drawn in all of them and is kept while unseen)
constexpr uint64_t kFlameGrace = 3;         // (frames a flame's draw may be missing before its light starts to fade: a draw skipped for a frame or two (a partly culled torch, a particle system's burst) must not blink it)
constexpr uint64_t kFlameFade = 6;          // (frames it then fades over before it is let go: a flame whose draw stopped (a stick burned out) is gone 9 frames after its last draw, about 0.2 s at 43 fps)
constexpr float kGlassPaneAreaMax = 6.0f;    // (square metres: an island of an opaque glass pane (glasspanes=) larger than this is a wall's face or a floor, not a pane: a window of the temple is about 1 x 2 m)
constexpr uint32_t kGlassPaneTrisMax = 16;   // (triangles: a pane is a quad or a few; an island of more is a surface of a model)
constexpr float kEmitFloor = 0.02f;         // (a measured draw whose mean rise has less luminance than this for 8 full frames in a row is no light: the program is refused for 900 frames)
constexpr float kPowerFloor = 0.005f;       // (pi x area x luminance in square metres: a flame light below this is dropped from the list, it would take triangles for nothing)
constexpr uint32_t kRefuseFrames = 900, kFaintRun = 8, kNoRiseRun = 60, kSteadyRun = 8, kSteadyEvery = 8, kCandidatesMax = 16;
constexpr float kPartial = 0.6f;             // (a measured frame updates a flame's record only when it saw at least this share of the pixels a fully visible flame changes (scaled by its projected area): else the last full record stands)
constexpr uint32_t kHoldAbsent = 30;       // (frames a held flame's place is in view with no draw of it before it is let go: about 0.7 s at 43 fps: the flame is out, or gone)
constexpr float kFlameConfirm = 1.0f;       // (metres: a game lamp this near a flame CONFIRMS it stands where it was seen (a wall torch has one): it is kept while its draw is out of view, never made a light of; a lamp is no light here)
constexpr float kParticleSizeDefault = 0.2f;   // (metres: the flame's radius when the records give no size)
constexpr float kJump = 30.0f;             // (metres the camera moves between two scene frames: another place)
constexpr uint64_t kGap = 120;             // (frames with no scene: a loading screen)
/// NVN blend factors the weight reads (gpu/render/nvn_api.h NVN_BLEND_FUNC_*)
constexpr int kBlendOne = 0x2, kBlendSrcAlpha = 0x5, kBlendOneMinusSrcAlpha = 0x6;

/// The classes of lit program whose emission is a light (vk_rt_emit.h GlowClass, the same values): `solid` draw words and textures at the vertex stage's coordinates;
/// `view` also a factor of the normal or the view vector (a rim) taken as 1; `residue` also an emission that no word of the material block gates (an experiment)
constexpr uint32_t kGlowSolid = 1, kGlowView = 2, kGlowResidue = 4;
/// and the glow family of #727's emission_note (vk_rt_scene.cpp; vk_rt_emit.h glow_family_of): the lit programs whose glow is the material block's words c5[106] * c5[75] / radius^2 *
/// a colour of the table * a mask texture, which the emission analysis calls `pixel` with a screen dependence
constexpr uint32_t kGlowFamily = 8;
/// RX_VK_RT_GLOW: `family` (#727's glow family alone), `solid` (the analysis' class solid alone), `view` (also its class pixel/view), `residue` (also its residue, all of them), `none`;
/// unset: the family, solid and view; anything else is that
inline uint32_t glow_from(const char* text) {
    if (!text || !*text) return kGlowFamily | kGlowSolid | kGlowView;
    if (!std::strcmp(text, "family")) return kGlowFamily;
    if (!std::strcmp(text, "solid")) return kGlowSolid;
    if (!std::strcmp(text, "view")) return kGlowSolid | kGlowView;
    if (!std::strcmp(text, "residue")) return kGlowFamily | kGlowSolid | kGlowView | kGlowResidue;
    if (!std::strcmp(text, "none")) return 0;
    return kGlowFamily | kGlowSolid | kGlowView;
}
/// #727's glow family (emission_note): the mean over the draw's vertices of min(1, (radius / d)^2), d the vertex's distance to the glow's point; -1 with no vertex
inline float glow_falloff(const std::vector<float>& points, float radius, const float point[3]) {
    double sum = 0;
    size_t n = 0;
    for (size_t i = 0; i + 3 <= points.size(); i += 3) {
        const float d2 = (points[i] - point[0]) * (points[i] - point[0]) + (points[i + 1] - point[1]) * (points[i + 1] - point[1]) + (points[i + 2] - point[2]) * (points[i + 2] - point[2]);
        if (!std::isfinite(d2)) continue;
        sum += d2 <= radius * radius ? 1.0 : static_cast<double>(radius) * radius / d2;
        n++;
    }
    return n ? static_cast<float>(sum / static_cast<double>(n)) : -1.0f;
}
/// The glow's colour (emission_note's `scale`, before its mask texture's mean): intensity * power / radius^2 * falloff * 0.5 (the wrapped N.L as a half) * c, at most 1000
inline float glow_scale(float intensity, float power, float radius, float falloff, float colour) {
    return std::min(intensity * power / (radius * radius) * falloff * 0.5f * std::max(colour, 0.0f), 1000.0f);
}

/// What the switches ask for
struct Tuning {
    bool on = false;
    // RX_VK_RT_EMITTER_GAIN: the start of the Ray tracing: lantern light row; no light is made with it (apply_gain gives it). The default is 1.25^-5 = 0.8^5, the row's step 13
    // (rt_emitter_gain.h kGainDefaultStep): chosen by the owner by eye on 2026-11-16 in the final picture with the deferred lantern light and its highlights, in the Market, Kakariko and
    // Hyrule Field by night and day. It replaced x0.21, chosen before the highlights and the normal maps were in the light (and that replaced x0.0859, chosen in the Lamps view on a white
    // surface). Not a measured value: the game's own baked glow around the lanterns is under it
    float gain = 0.32768f;
    float cutoff = 0.02f;       // RX_VK_RT_EMITTER_CUTOFF
    float range_max = 30.0f;    // RX_VK_RT_EMITTER_RANGE (metres)
    uint32_t keep = 0;          // RX_VK_RT_EMITTER_KEEP (frames; 0: for the area)
    float colour_max = 100.0f;  // RX_VK_RT_EMITTER_MAX (a light's colour at its surface)
    float bulb_radius = 0.15f;  // RX_VK_RT_BULB_RADIUS (metres)
    float pane_share = 0.5f;    // RX_VK_RT_PANE_SHARE (the part of a pane's folded colour that is light: the texture's mean, unknown)
    bool panes = true;          // RX_VK_RT_PANES
    float island_gap = 0.5f;    // RX_VK_RT_ISLAND_GAP: islands of a draw within this times the larger one's half-diagonal are one shape (0: none)
    uint32_t glow = kGlowSolid | kGlowView;   // RX_VK_RT_GLOW: which classes of lit programs make lights (vk_rt_emit.h lit_of)
};
inline float positive(const char* text, float otherwise, float low, float high) {
    if (!text || !*text) return otherwise;
    const float v = static_cast<float>(std::atof(text));
    return std::isfinite(v) && v >= low && v <= high ? v : otherwise;
}
/// RX_VK_RT_EMITTERS: 0 or 1; unset (null or empty): on when the lamp list is read (RX_VK_RT_LIGHTS), else off. It never works without the list
inline Tuning tuning_from(bool lights_on, const char* on, const char* gain, const char* cutoff, const char* range, const char* keep, const char* colour_max,
                          const char* bulb_radius, const char* pane_share = nullptr, const char* panes = nullptr, const char* glow = nullptr, const char* island_gap = nullptr) {
    Tuning t;
    t.on = lights_on && (on && *on ? std::atoi(on) != 0 : true);
    t.gain = positive(gain, t.gain, 0.0f, 1e4f);
    t.cutoff = positive(cutoff, t.cutoff, 1e-6f, 1e3f);
    t.range_max = positive(range, t.range_max, 0.1f, 1e4f);
    t.keep = static_cast<uint32_t>(positive(keep, 0.0f, 0.0f, 1e7f));
    t.colour_max = positive(colour_max, t.colour_max, 1e-3f, 1e6f);
    t.bulb_radius = positive(bulb_radius, t.bulb_radius, 0.01f, 5.0f);
    t.pane_share = positive(pane_share, t.pane_share, 0.0f, 100.0f);
    t.panes = panes && *panes ? std::atoi(panes) != 0 : true;
    t.glow = glow_from(glow);
    t.island_gap = positive(island_gap, t.island_gap, 0.0f, 100.0f);
    return t;
}

/// What an unlit draw gives (vk_rt_emit.h Unlit and Bounds, as the hook reads them)
struct BulbDraw {
    float rgb[3]{}, alpha = 1.0f;
    bool exact = false, alpha_exact = true, blended = false;
    int src = 0, dst = 0;
    bool placed = false;            // (an indexed triangle list with a position: the bounds below are there)
    float centre[3]{};              // (the mesh's centre in the world, the object block's matrix applied, no origin)
    float radius = 0;               // (the mesh's radius in the world)
    uint32_t tris = 0;
    // (a textured unlit draw, a flame's candidate: the folded colour takes the texture as 1, an upper bound)
    bool flame = false, depth_test = false, depth_write = true;
    uint64_t mesh = 0;              // (the draw's vertex buffer's key: the same for a flame that moves)
    bool particle = false;          // (a particle system's draw: its colour is the program's, texture and screen factors taken as 1; alpha blends and a bluer hue are looked at on their own terms)
};
/// Why a draw gave no light (the status line counts them)
enum Verdict : uint32_t { kTaken = 0, kNotBulb, kNoBlend, kBlendUnknown, kNotExact, kDim, kShape, kNoPlace, kFar, kHasLamp, kCapped, kPending, kShapeArea, kShapeLarge, kShapeTris, kShapeSmallPane,
                          kShapeFairy, kFlameOff, kFlameDepth, kFlameBlend, kFlameHue, kFlameSize, kFlameLit, kFlameLayout, kFlameLive, kFlameSpread, kFlameHaze, kFlameSpark, kVerdicts };
inline const char* verdict_name(uint32_t v) {
    static const char* names[kVerdicts] = {"taken", "not a bulb", "not blended", "blend unknown", "colour not exact", "dim", "shape", "no place", "far", "has a game lamp", "list full", "program not read yet",
                                          "shape: area under the glass minimum (0.02 m2)", "shape: area over 400 m2", "shape: over 1024 triangles in a shape", "shape: a flat surface under the pane minimum (0.04 m2)",
                                          "shape: the fairy's", "flame: switched off (flames=0)", "flame: not a world sprite (depth test off or depth write on)", "flame: not additive",
                                          "flame: not warm (flames=1 takes red over blue, flames=2 any hue)", "flame: size or triangles out of range", "flame: a lit program (a lighting loop: the world's light on a particle)", "flame: no layout of the records found",
                                          "flame: no live particle read", "flame: the live particles are spread wider than a flame", "flame: a program that shows the scene behind it (a refraction, a haze, a distortion): no emission of its own",
                                          "flame: a spark (a sprite under 10 cm)"};
    return v < kVerdicts ? names[v] : "?";
}
/// The weight of a blend: what fraction of the colour reaches the picture; negative when the blend is not one we know
inline float blend_weight(int src, int dst, float alpha) {
    if (src == kBlendOne) return 1.0f;
    if (src == kBlendSrcAlpha && (dst == kBlendOneMinusSrcAlpha || dst == kBlendOne)) return alpha;
    return -1.0f;
}

/// A light of the list
/// kWindow: a flat pane made from a program whose colour depends on the view (a fade by the angle of the normal and the view: the game's view-dependent windows), lit at the value it has
/// looked at head-on, from the pane's own side: an area light like kPane's, told apart for the list, the marks and the counts
enum Kind : uint32_t { kBulb = 0, kPane = 1, kGlass = 2, kWindow = 3 };
inline const char* kind_name(uint32_t k) { return k == kBulb ? "bulb" : k == kPane ? "pane" : k == kGlass ? "glass" : k == kWindow ? "window" : "?"; }
/// One real pane of a group (an island of the draw's triangles, seen as a rectangle in the group's plane): its centre, its two half-axes (vectors: the rectangle is
/// centre + s u + t v, s and t in -1..1) and the area of the island's triangles, which is what a random pane is chosen by
struct Patch {
    float c[3]{}, u[3]{}, v[3]{}, area = 0;
};
/// The point of a pane's rectangle nearest to p (the shader's rt_pane_closest does the same), and the distance squared to it
inline float patch_closest(const Patch& k, const float p[3], float out[3]) {
    const float d[3] = {p[0] - k.c[0], p[1] - k.c[1], p[2] - k.c[2]};
    const float uu = k.u[0] * k.u[0] + k.u[1] * k.u[1] + k.u[2] * k.u[2], vv = k.v[0] * k.v[0] + k.v[1] * k.v[1] + k.v[2] * k.v[2];
    const float s = uu > 1e-12f ? std::clamp((d[0] * k.u[0] + d[1] * k.u[1] + d[2] * k.u[2]) / uu, -1.0f, 1.0f) : 0.0f;
    const float t = vv > 1e-12f ? std::clamp((d[0] * k.v[0] + d[1] * k.v[1] + d[2] * k.v[2]) / vv, -1.0f, 1.0f) : 0.0f;
    float d2 = 0;
    for (int i = 0; i < 3; i++) {
        out[i] = k.c[i] + s * k.u[i] + t * k.v[i];
        d2 += (p[i] - out[i]) * (p[i] - out[i]);
    }
    return d2;
}
/// The pane a random number picks, by area (the shader's rt_pane_pick): the first whose running area passes pick * the total; -1 for none
inline int patch_pick(const Patch* k, uint32_t n, float pick) {
    float total = 0;
    for (uint32_t i = 0; i < n; i++) total += std::max(k[i].area, 1e-6f);
    if (n == 0) return -1;
    float run = 0;
    for (uint32_t i = 0; i < n; i++) {
        run += std::max(k[i].area, 1e-6f);
        if (pick * total < run) return static_cast<int>(i);
    }
    return static_cast<int>(n) - 1;
}

struct Emitter {
    uint32_t kind = kBulb;
    float place[3]{};
    float colour[3]{};          // (as a lamp record's, the game's units)
    float radius = 0, range = 0;   // (world, metres)
    float normal[3]{}, area = 0;   // (a flat pane: its outward normal (unit) and its area, square metres)
    bool flat = false;             // (a pane: an area emitter; else a sphere)
    float bound = 0;               // (a pane's or glass's bounds' radius, metres; 0: not known)
    float stop = 0;                // (metres: a shadow ray stays outside this radius round the light, its own geometry's; 0: the radius only)
    uint32_t pieces = 1, groups = 1;   // (islands this light's shape is made of, and the shapes its draw has: for the log)
    bool textured = false;         // (the colour has a texture in it, taken as `pane_share`: a guess; a bulb's is the game's own)
    uint64_t absorbed = 0;         // (the key of the light that stands for this one: a glass whose lantern has a bulb)
    uint64_t program = 0;
    uint64_t key = 0;
    uint64_t seen = 0;          // (the frame of its last draw)
    uint32_t frames_drawn = 0;  // (ours: the distinct frames it was drawn in: a sprite of a particle system is drawn in a few, a lantern's bulb in all of them)
    float shown[3]{};           // (the colour it was drawn with, before the weights: for the log)
    // (a flat pane's real panes, for `panes=point`: at most kPatchesMax, the largest by area; 40 bytes each, 320 in all, per light on the CPU; on the GPU 48 bytes each in the grid's pane region)
    Patch patches[kPatchesMax]{};
    uint32_t n_patches = 0, patches_dropped = 0;
    float flatness = 1.0f;      // (a pane's |sum of area-weighted normals| / area: 1 a plane; the rule that makes it a pane is kFlat, `paneflat=` can ask for more)
    // (the path mode's emissive triangles, rt_emissive.h: the real triangles of a pane's or a glass's shape in the world, nine floats each, outward by the winding, the largest kTrisPerLight by area;
    // shared with the island cache; a bulb has none here, its ball is made from its place and drawn radius; the slot is the material slot of the draw's geometry once the scene has seen it)
    std::shared_ptr<const std::vector<float>> tris;
    uint32_t tris_dropped = 0;
    uint32_t slot = 0xffffffffu;
    bool slot_has_record = false;   // (the slot has an emission record to read: the glow family's, or a window's own)
    bool withheld = false;          // (the draw is withheld from the emission records: cloth, not planes, a folded colour above the bound: not in the emissive list)
    float drawn_radius = 0;         // (a bulb: the radius of the ball the game draws, not the light's chosen radius)
    // (a bulb that stands for a lantern whose glass was merged into it (merge_glass): that glass's triangles, slot and area. A shadow ray to the ball inside it meets the glass, which is in the top level;
    // the path mode's emissive list takes the glass's triangles for the lantern and not the ball)
    std::shared_ptr<const std::vector<float>> glass_tris;
    uint32_t glass_slot = 0xffffffffu;
    bool glass_has_record = false;
    float glass_area = 0;
    // (a flame: a bulb's light whose drawn thing is a sprite, textured, additive, in the world. Its proxy for the path mode is an ellipsoid of the sprite's size, its radiance the drawn colour times the
    // coverage, spread so that the intensity seen from any side is the sprite's: see make_flame)
    bool flame = false;
    uint64_t mesh = 0;              // (the sprite's mesh: a flame that moves is found again by it)
    float width = 0, height = 0;    // (the proxy's semi-axes, metres)
    bool particle = false;          // (made from the live particles of a draw read from the game's records)
    bool sprite = false;            // (a lane of a flip-book flame: one sprite's quad this frame, rt_flame_sprite.h; its record is evaluated on the GPU every frame)
    uint32_t lane = 0;
    bool glass_sky = false;         // (the pane's `record` is the sky measured behind its draw: kHasSky)
    bool glass = false;             // (an opaque glass pane of the glass set: radiates to both faces, by the cosine of the face the receiver is on)
    bool hold = false;              // (a flame mesh's light, held: its last triangles and record stand while its draw is covered or out of view; let go when its place is in view and no flame is drawn there, release_held)
    uint32_t absent = 0;            // (frames its place has been in view with no draw of it)
    float sprite_power = 0;         // (the sprite's upper bound, texture as 1: luminance times area, for the status and the cells' ranking)
    bool ember = false;             // (its particles are displaced from their emitter's origin: embers and sparks rising from a torch. An ember system adds nothing of its own where a body of the same emitter is held)
    float fade = 1.0f;              // (a flame whose draw stopped: 1 while drawn (or for kFlameGrace frames), then down to 0 over kFlameFade)
    // (one emission value a surface, docs/ray-tracing.md, One emission value a surface: `record` is what this surface's emission record holds as the host knows it (a window's, a glass's, a pane's: the folded
    // colour times the pane share, an ESTIMATE; a family's: the same, for ranking only, the record is the texture's mean times the draw's words), `slot_estimate` that the slot's record is an estimate and
    // not a texture mean; a bulb's `radiance` is the drawn colour times the blend's weight, not capped: the list's ball radiates it whole)
    float record[3]{}, radiance[3]{};
    bool slot_estimate = false, glass_estimate = false;
    bool sun_passes = false;        // (ours: sunpass=1 and its opening is confirmed: the sun's ray passes it, the far-face term keeps no sun)
    bool guided = false;            // (ours: the emission guide's light: its record is measured on the guide image)
    float glass_record[3]{};
    float proxy_gain = 1.0f;        // (the proxy's radiance over the colour: 8 R^2 over the proxy's area)
    float moved = 0;                // (metres the flame has moved since it was first drawn, for the status)
};
inline float peak(const Emitter& e) { return std::max({e.colour[0], e.colour[1], e.colour[2]}); }
/// A pane's kinds: a window is a pane whose program depends on the view
inline bool is_pane(const Emitter& e) { return e.kind == kPane || e.kind == kWindow; }
inline float strength(const Emitter& e) { return peak(e) * (is_pane(e) && e.flat ? e.area : 1.0f); }
/// The weight of a light's size: the area of a flat pane, else the radius squared (a sphere's far field is C R^2)
inline float weight(const Emitter& e) { return is_pane(e) && e.flat ? e.area : e.radius * e.radius; }
/// The live gain (the Ray tracing: lantern light row, rt_emitter_gain.h) on a light as the passes get it: its colour times `gain`, nothing else (not its range, radius
/// or place, nor whether it is made or given). The held light keeps the colour it was made with
inline void apply_gain(Emitter& e, float gain) {
    for (float& c : e.colour) c *= gain;
}
/// A window DRAW's emission record for the path mode (alpha 3 in `materials.m[4096 + slot]`: "a glowing class that is on now and has no mean of its own": the pass measures the glow from the game's
/// own colour). The folded colour is an upper bound, which is exactly what the record's rgb is for; a program is WITHHELD (never flagged) when its panes are not planes (|sum of area-weighted normals| / area
/// under kWindowFlatMin: cloth that billows is no window, the 7b79f case at 0.82 to 0.92 where the log's windows are 1.00) or its folded colour is above kWindowBoundMax (47 for 7b79f, the windows' are
/// 0.1 to 5): neither is evidence of emission. Judged per DRAW and per PANE: a draw is withheld when none of its panes (islands) is a plane, not when its worst shape merged round a corner is not
constexpr float kWindowFlatMin = 0.95f, kWindowBoundMax = 16.0f, kWindowBoundMargin = 1.25f;
inline bool window_emission_ok(float flatness, float peak_rgb) { return flatness >= kWindowFlatMin && peak_rgb <= kWindowBoundMax; }
/// The record's rgb: the folded upper bound per channel with a margin
inline float window_bound(float folded) { return std::max(folded, 0.0f) * kWindowBoundMargin; }

/// A flat pane's range for its colour: where the unwindowed E = L A / (d^2 + A) has fallen to cutoff, at least two radii, at most range_max (make_pane's rule)
inline float flat_range(const Emitter& e, const Tuning& t) {
    const float reach = std::sqrt(std::max(peak(e) * e.area / t.cutoff - e.area, 0.0f));
    return std::clamp(reach, 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
}
/// A light's range for its colour and a cutoff (make_bulb's and make_pane's rules, with `t.cutoff` the cutoff asked: the sphere's irradiance C R^2 / d^2, or a flat pane's L A / (d^2 + A),
/// fallen to it; at least two radii, at most the range cap)
inline float range_for(const Emitter& e, const Tuning& t) {
    if (e.kind == kPane || e.kind == kWindow ? e.flat : false) return flat_range(e, t);
    return std::clamp(e.radius * std::sqrt(peak(e) / t.cutoff), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
}
/// The look settings' (rt_look.h) say on a light's RANGE: a window's range follows its own strength (the window light row: the rule above for the colour it is given with, so a
/// window turned up reaches further and one turned down less), then every light's range is scaled by the Light reach row (not under the radius). The lantern light and the warmth
/// never change a range. The values at their defaults change nothing
inline void apply_range(Emitter& e, const rt::look::EmitterValues& v, const Tuning& t, float relative_cutoff = 0.0f) {
    if (relative_cutoff > 0.0f) {   // (`relcut=`: the range where the light gives that much, for the colour the passes get it with, not the fixed cutoff: see relative_cutoff)
        Tuning relative = t;
        relative.cutoff = relative_cutoff;
        Emitter lit = e;
        apply_gain(lit, e.kind == kWindow ? v.lantern * v.window : v.lantern);
        e.range = range_for(lit, relative);
    } else if (e.kind == kWindow && v.window != 1.0f && e.flat) {
        Emitter lit = e;
        for (float& c : lit.colour) c *= v.window;
        e.range = flat_range(lit, t);
    }
    if (v.reach != 1.0f) e.range = std::max(e.range * v.reach, e.radius);
}
/// The look settings' say on a light's COLOUR as the passes get it: the lantern light's gain (a window's times the window light's too), then the warmth (its luminance kept), then
/// `fade` (the light's fade in or out). Nothing else of the light changes
inline void apply_colour(Emitter& e, const rt::look::EmitterValues& v, float fade) {
    apply_gain(e, (e.kind == kWindow ? v.lantern * v.window : v.lantern) * fade);
    rt::look::tint(e.colour, v.warmth);
}
// ---- the live words of the lamp shadows' control file (RX_VK_RT_LAMPS_CTL) that are the lights': what each is for is in docs/ray-tracing.md, Lantern lights in the picture ------------------
/// `panes=centre|point` (the Lamps picture and the deferred way: where the shadow ray of a pane goes), `panelights=0|1` (RX_VK_RT_PANES), `islandgap=<x>` (RX_VK_RT_ISLAND_GAP), `relcut=<share>`,
/// `keep=<frames>`. The defaults are today's behaviour: the centre, the panes lights, the environment's gap, no relative cut, no live keep
struct Live {
    bool point = false;         // (`panes=point`: a pane's shadow ray goes to a point of one of the group's real panes)
    bool pane_lights = true;    // (`panelights=0|1`: the panes (windows and other flat glowing surfaces) are lights at all)
    float island_gap = -1.0f;   // (`islandgap=`: -1 the environment's, else the value; a change makes the panes again from their draws)
    float relcut = 0.0f;        // (`relcut=`: 0 the fixed numbers)
    int keep = -1;              // (`keep=`: -1 not asked, the environment's RX_VK_RT_EMITTER_KEEP; 0 and up asked: 0 for the area as today)
    float pane_flat = 0.0f;     // (`paneflat=<x>`: a pane needs |sum|/area of at least this to be a light, 0 the rule's kFlat only: a curved or crumpled surface (cloth, bunting) is no window)
    int flames = -1;            // (`flames=0|1|2`: the flames of the textured unlit sprites and the particle systems are lights: 0 not (counted, by program), 1 the warm ones, 2 every hue; -1 not asked: 1 in the path-traced mode (a dungeon is black without them), else 0)
    uint64_t flame_prog[4]{};   // (`flameprog=<key>`: up to four more programs the flames treat as the flip-book family, for the next check run to wire in what the pixel history names; 0 none)
    bool flame_census_all = false;   // (`flamecensus=2`: every blended draw is counted, not only the depth-tested ones that read storage blocks)
    bool flame_census = false;  // (`flamecensus=0|1`: the programs of blended, depth-testing draws that read storage blocks (a flame is a particle system) are counted and their records decoded: rt_flame_census.h)
    bool flame_lamp = false;    // (`flamelamp=1`: a flame next to a game lamp is kept: for the path mode, which does not use the game's lamps)
    int sun_pass = 0;           // (`sunpass=0|1`: the sun's ray passes a confirmed opening (the instances of its object block that stand in its footprint have the pass mask, rt_sunpass.h) and the pane keeps no sun in its far-face term: not tried in the game yet, 0 off)
    int list_level = 0;         // (`listlevel=0|1`: the emissive cell lists' cut follows the picture's level and a window is weighed by the daylight it passes: not tried in the game yet, 0 the old cut)
    int emit_auto = -1;         // (`emitauto=0|1`: the general rule decides which draws are emitters by the game's own data, not a list: -1 not asked: off, until the census has been looked at)
    int emit_census = 0;        // (`emitcensus=<frames>`: every draw the rule takes and every draw it refuses, with the reason, for that many frames, then once)
    int flame_hold = -1;        // (`flamehold=0|1`: a flame mesh's light is held while its flame is covered and while it is out of view; -1 not asked: on)
    float flame_gain = 0.0f;    // (`flamegain=<x>`: the flames' light times x beside the glow strength, 0 the default 1)
    int glass_panes = -1;       // (`glasspanes=0|1|2|3`: 2 is the trial, 3 the intake's account, see vk_rt_glass.h and the docs; an opaque glass pane of the glass set (rt_glass: found by the emitters, `glassprog=`, `glasspick=`) is a window of the emissive list; -1 not asked: on)
    float window_share = 0.0f;  // (`windowshare=<x>`: the share of what arrives on a window pane's other face that it lets through, 0 the shader's 0.5)
    float pane_max = 0.0f;      // (`panemax=<L>`: a pane whose radiance (before the gain) is above this is no light, 0 none: a glow that never changes with the time of day is no window)
};
/// One word: true when it is one of these words
inline bool apply_live_word(const char* word, Live& live) {
    if (!std::strncmp(word, "panes=", 6)) return live.point = !std::strcmp(word + 6, "point"), true;
    if (!std::strncmp(word, "panelights=", 11)) return live.pane_lights = std::atoi(word + 11) != 0, true;
    if (!std::strncmp(word, "islandgap=", 10)) {
        const float v = static_cast<float>(std::atof(word + 10));
        return live.island_gap = std::isfinite(v) && v >= 0.0f && v <= 100.0f ? v : -1.0f, true;
    }
    if (!std::strncmp(word, "relcut=", 7)) {
        const float v = static_cast<float>(std::atof(word + 7));
        return live.relcut = std::isfinite(v) && v > 0.0f ? std::min(v, 1.0f) : 0.0f, true;
    }
    if (!std::strncmp(word, "paneflat=", 9)) {
        const float v = static_cast<float>(std::atof(word + 9));
        return live.pane_flat = std::isfinite(v) && v > 0.0f ? std::min(v, 1.0f) : 0.0f, true;
    }
    if (!std::strncmp(word, "panemax=", 8)) {
        const float v = static_cast<float>(std::atof(word + 8));
        return live.pane_max = std::isfinite(v) && v > 0.0f ? v : 0.0f, true;
    }
    if (!std::strncmp(word, "sunpass=", 8)) return live.sun_pass = std::atoi(word + 8) != 0 ? 1 : 0, true;
    if (!std::strncmp(word, "listlevel=", 10)) return live.list_level = std::atoi(word + 10) != 0 ? 1 : 0, true;
    if (!std::strncmp(word, "emitauto=", 9)) return live.emit_auto = std::atoi(word + 9) != 0 ? 1 : 0, true;
    if (!std::strncmp(word, "emitcensus=", 11)) return live.emit_census = std::min(std::max(std::atoi(word + 11), 0), 6000), true;
    if (!std::strncmp(word, "flamehold=", 10)) return live.flame_hold = std::atoi(word + 10) != 0 ? 1 : 0, true;
    if (!std::strncmp(word, "flamegain=", 10)) {
        const float v = static_cast<float>(std::atof(word + 10));
        return live.flame_gain = std::isfinite(v) && v > 0.0f ? std::min(v, 100.0f) : 0.0f, true;
    }
    if (!std::strncmp(word, "glasspanes=", 11)) return live.glass_panes = std::min(std::max(std::atoi(word + 11), 0), 3), true;
    if (!std::strncmp(word, "windowshare=", 12)) {
        const float v = static_cast<float>(std::atof(word + 12));
        return live.window_share = std::isfinite(v) && v > 0.0f ? std::min(v, 4.0f) : 0.0f, true;
    }
    if (!std::strncmp(word, "flames=", 7)) {
        const long v = std::strtol(word + 7, nullptr, 10);
        return live.flames = v >= 0 && v <= 2 ? static_cast<int>(v) : 0, true;
    }
    if (!std::strncmp(word, "flameprog=", 10)) {
        const uint64_t key = std::strtoull(word + 10, nullptr, 16);
        for (uint64_t& slot : live.flame_prog)
            if (slot == key) return true;
        for (uint64_t& slot : live.flame_prog)
            if (!slot) return slot = key, true;
        return true;
    }
    if (!std::strncmp(word, "flamecensus=", 12)) return live.flame_census = std::atoi(word + 12) != 0, live.flame_census_all = std::atoi(word + 12) >= 2, true;
    if (!std::strncmp(word, "flamelamp=", 10)) return live.flame_lamp = std::atoi(word + 10) != 0, true;
    if (!std::strncmp(word, "keep=", 5)) {
        const long v = std::strtol(word + 5, nullptr, 10);
        return live.keep = v >= 0 && v < 10000000 ? static_cast<int>(v) : -1, true;
    }
    return false;
}
/// The file's whole text (blank-separated words): whether any of these changed
inline bool apply_live_text(const char* text, Live& live) {
    const Live before = live;
    const char* gaps = " \r\n\t";
    std::string all(text);
    for (size_t at = all.find_first_not_of(gaps); at != std::string::npos;) {
        const size_t end = all.find_first_of(gaps, at);
        apply_live_word(all.substr(at, end == std::string::npos ? std::string::npos : end - at).c_str(), live);
        at = end == std::string::npos ? end : all.find_first_not_of(gaps, end);
    }
    return live.point != before.point || live.pane_lights != before.pane_lights || live.island_gap != before.island_gap || live.relcut != before.relcut || live.keep != before.keep || live.pane_flat != before.pane_flat || live.pane_max != before.pane_max || live.flames != before.flames || live.flame_lamp != before.flame_lamp || live.flame_census != before.flame_census || live.flame_census_all != before.flame_census_all || live.window_share != before.window_share || live.glass_panes != before.glass_panes || live.flame_hold != before.flame_hold || live.emit_auto != before.emit_auto || live.list_level != before.list_level || live.sun_pass != before.sun_pass || live.emit_census != before.emit_census || live.flame_gain != before.flame_gain || std::memcmp(live.flame_prog, before.flame_prog, sizeof live.flame_prog) != 0;
}
/// The scene's light now, in the units a lamp's colour has (the sun's colour is the unit): the luminance of the sun's colour plus that of the hemisphere's ambient times the game's
/// ambient scale (the light block's words c6[20..22], c6[292..298], c6[272]: the baked probes' light is in no word of it, so by night and under cover this is the sun's or the moon's alone).
/// 0: not read, and `relcut=` does nothing
inline float scene_light_of(const float sun[3], const float sky[3], const float ground[3], float ambient_scale) {
    const auto luma = [](const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
    const float v = luma(sun) + 0.5f * (luma(sky) + luma(ground)) * ambient_scale;
    return std::isfinite(v) && v > 0.0f ? v : 0.0f;
}
/// The irradiance a light must still give, by `relcut=<share>`: that share of the scene's light now; 0 (the fixed numbers: kMinColour, kPaneMin and the cutoff) when either is 0
inline float relative_cutoff(float relcut, float scene_light) { return relcut > 0.0f && scene_light > 0.0f ? relcut * scene_light : 0.0f; }
/// Whether a pane stays a light under `paneflat=` and `panemax=` (a light of another kind always does)
inline bool pane_allowed(const Emitter& e, const Live& live) {
    if (!is_pane(e) || !e.flat) return true;
    if (live.pane_flat > 0.0f && e.flatness < live.pane_flat) return false;
    if (live.pane_max > 0.0f && peak(e) > live.pane_max) return false;
    return true;
}
/// Whether a light is on under a relative cutoff: the colour the passes get it with has a peak of at least that
inline bool on_relative(const Emitter& lit, float cutoff) { return cutoff <= 0.0f || peak(lit) >= cutoff; }
/// `keep=<frames>`: a held light whose draw has not come for `age` frames is as it is up to `keep`, then fades to nothing over the next quarter of that, and is let go after
inline float keep_fade(uint64_t age, uint32_t keep) {
    if (keep == 0 || age <= keep) return 1.0f;
    const float quarter = 0.25f * static_cast<float>(keep);
    return std::max(0.0f, 1.0f - static_cast<float>(age - keep) / quarter);
}
inline uint32_t keep_gone(uint32_t keep) { return keep + keep / 4 + 1; }

/// What becomes of a held light when the grid is made: it is entered, or a game lamp is there, or another light stands for it
enum class Fate : uint8_t { kGiven, kLamp, kMerged };
inline const char* fate_name(Fate f) { return f == Fate::kGiven ? "yes (in the grid)" : f == Fate::kLamp ? "no (a game lamp is there)" : "no (merged)"; }
struct Row {
    Emitter e;
    float strength = 0;   // (peak colour times weight: nothing of the camera in it)
    Fate fate = Fate::kGiven;
};
struct Rank {
    uint32_t given = 0, lamped = 0, merged = 0;
};

inline uint64_t key_of(const float place[3], uint32_t kind = kBulb) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ kind;
    const float cell = kind == kPane || kind == kWindow ? kPaneCell : kind == kGlass ? kGlassCell : kCell;
    for (int i = 0; i < 3; i++) {
        const uint64_t q = static_cast<uint64_t>(static_cast<int64_t>(std::llround(static_cast<double>(place[i]) / cell)));
        h = (h ^ q) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return h;
}

/// The light for a bulb draw, or why not. `eye`: the camera (null: no distance test)
inline Verdict make_bulb(const BulbDraw& d, const Tuning& t, const float* eye, uint64_t program, Emitter& out) {
    if (!d.blended) return kNoBlend;
    const float w = blend_weight(d.src, d.dst, d.alpha);
    if (w < 0.0f) return kBlendUnknown;
    if (!d.exact || !d.alpha_exact) return kNotExact;
    float c[3], cmax = 0.0f;
    for (int i = 0; i < 3; i++) {
        c[i] = std::isfinite(d.rgb[i]) ? std::max(d.rgb[i], 0.0f) * w : 0.0f;
        cmax = std::max(cmax, c[i]);
    }
    if (!d.placed) return kNoPlace;
    Emitter e;
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(d.centre[i])) return kNoPlace;
        e.place[i] = d.centre[i];
    }
    e.kind = kBulb, e.program = program, e.key = key_of(e.place);
    out = e;   // (its place and key, for a caller that drops the light a dim draw leaves)
    if (!(cmax >= kMinColour) || !std::isfinite(cmax)) return kDim;
    if (d.tris == 0 || d.tris > kBulbTrisMax || !(d.radius <= kBulbRadiusMax)) return kShape;
    if (eye) {
        const float dx = e.place[0] - eye[0], dy = e.place[1] - eye[1], dz = e.place[2] - eye[2];
        if (!(dx * dx + dy * dy + dz * dz <= kFarMax * kFarMax)) return kFar;
    }
    e.radius = t.bulb_radius;
    float scale = 1.0f;
    if (cmax > t.colour_max) e.radius = t.bulb_radius * std::sqrt(cmax / t.colour_max), scale = t.colour_max / cmax;
    for (int i = 0; i < 3; i++) e.colour[i] = c[i] * scale, e.shown[i] = d.rgb[i], e.radiance[i] = c[i];
    const float p = peak(e);
    e.range = std::clamp(e.radius * std::sqrt(p / t.cutoff), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
    e.kind = kBulb, e.program = program, e.key = key_of(e.place);
    e.drawn_radius = d.radius;
    out = e;
    return std::isfinite(e.range) ? kTaken : kNoPlace;
}

/// The light for a flame's candidate: a textured unlit draw that blends additively into the world, tests depth and does not write it, is a few small quads of a warm colour. `mode`: 0 off (the verdict says
/// what it would have been after the others: the status counts them), 1 warm colours, 2 any hue. The colour is the folded colour (the texture taken as 1) times the blend's weight times kFlameCoverage:
/// a guess of the texture's mean, so the power is half an order exact. The proxy (an ellipsoid of the sprite's bounds) is given the radiance that keeps the intensity the sprite shows from any side:
/// the sprite's visible area 2 R^2 (a square of half diagonal R) times its radiance, over the proxy's mean projected area (a quarter of its surface), so L_proxy = 8 R^2 L / area
inline Verdict make_flame(const BulbDraw& d, const Tuning& t, const float* eye, uint64_t program, int mode, Emitter& out) {
    if (!d.blended) return kNoBlend;
    // (smoke, dust and decals blend by the inverse of the alpha: they darken as much as they add; a particle flame's own sprite is drawn that way too, and is taken)
    if (d.dst != kBlendOne && !(d.particle && d.src == kBlendSrcAlpha && d.dst == kBlendOneMinusSrcAlpha)) return kFlameBlend;
    const float w = blend_weight(d.src, d.dst, d.alpha);
    if (w < 0.0f) return kBlendUnknown;
    if (!d.depth_test || d.depth_write) return kFlameDepth;
    if (!d.placed) return kNoPlace;
    if (!(d.radius >= kFlameRadiusMin && d.radius <= kFlameRadiusMax) || d.tris == 0 || d.tris > kFlameTrisMax) return kFlameSize;
    if (mode != 2) {
        const float r = d.rgb[0], g = d.rgb[1], b = d.rgb[2];
        // (a sprite's hue lives in its texture, taken as 1: a particle flame's tint is often white, so only a clearly cold one (Navi's blue) is refused there)
        const bool warm = d.particle ? b <= 1.25f * r && g <= 1.25f * r : r >= g && g >= b * 0.9f && b <= 0.6f * r;
        if (!warm) return kFlameHue;
    }
    BulbDraw b = d;
    b.exact = b.alpha_exact = true;
    b.alpha = std::clamp(d.alpha, 0.0f, 1.0f);
    for (float& c : b.rgb) c *= kFlameCoverage;
    b.radius = std::min(d.radius, kBulbRadiusMax), b.tris = std::min(d.tris, kBulbTrisMax);
    Emitter e;
    const Verdict v = make_bulb(b, t, eye, program, e);
    if (v != kTaken) return v;
    e.flame = true, e.mesh = d.mesh, e.drawn_radius = d.radius;
    e.width = kFlameWidth * d.radius, e.height = kFlameHeight * d.radius;
    {   // (the proxy ellipsoid's area (Knud Thomsen's approximation, 7 % over the 80-triangle mesh) and the radiance gain that keeps the sprite's intensity: 8 R^2 over it)
        const float a = e.width, h = e.height, k = 1.6075f;
        const float area = 4.0f * 3.14159265f * std::pow((std::pow(a * h, k) * 2.0f + std::pow(a * a, k)) / 3.0f, 1.0f / k) * 0.93f;
        e.proxy_gain = area > 0.0f ? 8.0f * d.radius * d.radius / area : 1.0f;
    }
    out = e;
    return mode == 0 ? kFlameOff : kTaken;
}

/// What one draw of a particle system is, as read: the facts `make_particle_flame` decides on
struct ParticleDraw {
    bool depth_test = false, depth_write = true, blended = false;
    int src = 0, dst = 0;
    uint32_t fragment = 0;            // (0 unlit, 1 unlit but screen-dependent: taken as 1, 2 lit (a lighting loop), 3 not read yet, 4 no texture)
    bool layout = false;              // (the vertex stage's records were found)
    uint32_t read = 0, live = 0;      // (instances read, and those with a place)
    float centre[3]{}, spread = 0;    // (the live particles' EMITTER ORIGINS' centre (a record's matrix at its local origin), and the radius they lie within round it: the light stands at the origin, not at a spark)
    bool displaced = false;           // (a live particle is off its emitter's origin: embers, sparks)
    float scale = 0;                  // (a size the records give, 0 none)
    float rgb[3]{}, alpha = 1.0f;     // (the program's folded colour, textures and screen factors as 1)
    uint64_t mesh = 0;
    bool flipbook = false;            // (the fragment stage is the flip-book flame family's, kFlipbookHash)
    float quad = 0;                   // (the largest side of the sprites' quads this draw puts in the world, metres; 0 not known)
};
/// The flame a particle system's draw is, or why not. The rules, in order: it blends and tests depth and does not write it; the program is unlit (a lighting loop is the world's light on a particle:
/// smoke, dust, Navi's lit glow); the records' layout was found and a live particle read; the live particles lie within kParticleSpread of their centre (a trail of embers or a dust cloud is wider); then
/// make_flame's own: the blend, the size, the hue, the colour. `mode`: 0 off (told), 1 and 2 as make_flame. The place is the live particles' centre; the radius the spread and the records' size
inline Verdict make_particle_flame(const ParticleDraw& p, const Tuning& t, const float* eye, uint64_t program, int mode, Emitter& out) {
    if (!(p.blended && p.depth_test && !p.depth_write)) return kFlameDepth;
    if (p.fragment == 2) return kFlameLit;
    if (p.fragment == 3) return kPending;
    if (p.fragment == 4) return kNotBulb;
    if (!p.flipbook) return kFlameHaze;   // (a fragment stage that is not the flip-book family's: a2debe06, 763b8ffd, a318afb9 read the scene behind them and bend it: they emit nothing)
    if (p.quad > 0.0f && p.quad < kSparkSize) return kFlameSpark;
    if (!p.layout) return kFlameLayout;
    if (p.live == 0) return kFlameLive;
    if (!(p.spread <= kParticleSpread)) return kFlameSpread;
    BulbDraw b;
    for (int c = 0; c < 3; c++) b.rgb[c] = p.rgb[c], b.centre[c] = p.centre[c];
    b.alpha = p.alpha, b.blended = true, b.src = p.src, b.dst = p.dst;
    b.placed = true, b.particle = true, b.flame = true, b.depth_test = p.depth_test, b.depth_write = p.depth_write, b.mesh = p.mesh ^ 0x9e3779b97f4a7c15ull;
    b.tris = 12;
    const float size = p.scale > 0.0f ? 0.25f * p.scale : kParticleSizeDefault;
    b.radius = std::clamp(std::max(p.spread + 0.5f * size, size), kFlameRadiusMin, kFlameRadiusMax);
    Emitter e;
    const Verdict v = make_flame(b, t, eye, program, mode, e);
    if (v != kTaken && v != kFlameOff) return v;
    e.particle = true, e.ember = p.displaced;
    out = e;
    return v;
}

// ---- which paths a draw takes (the hook's order, one place so a test can feed it each kind of draw: tests/test_rt_emitters_hook.cpp) ----------------------------------------------------------------------
/// The first split of `emitters::draw`: a skinned draw (a character) is no light; every other draw is looked at as a PANE (a glow family's, a glass, a window: the lit paths) when the panes are on, and a BLENDED draw
/// is first asked whether it is a bulb or a particle. The two are not exclusive: a blended draw takes both
struct DrawPlan {
    bool nothing = false, blend_paths = false, pane_paths = false;
};
inline DrawPlan draw_plan(bool skinned, bool blended, bool panes_on) {
    DrawPlan p;
    if (skinned) return p.nothing = true, p;
    p.blend_paths = blended, p.pane_paths = panes_on;
    return p;
}
/// What a blended draw is, by what `bulb_draw` finds: a bulb (an unlit program of draw words alone), a particle system (a program that reads storage blocks, depth tested and not written), a textured additive world
/// sprite with no storage block (counted, no light), or nothing. A particle system is a FLAME only for the flip-book family and with `flames` not 0; the other particle systems are counted and are no light
enum class BlendKind { kNothing, kBulb, kParticleFlame, kParticleNoLight, kSpriteCounted };
inline BlendKind blend_kind(bool plain_unlit, bool reads_storage, bool depth_test, bool depth_write, bool additive, bool flipbook, int flames) {
    if (plain_unlit) return BlendKind::kBulb;
    if (depth_test && !depth_write && reads_storage) return flipbook && flames != 0 ? BlendKind::kParticleFlame : BlendKind::kParticleNoLight;
    if (additive && depth_test && !depth_write) return BlendKind::kSpriteCounted;
    return BlendKind::kNothing;
}

/// A game lamp of the fairy's type near a place: Navi's system, not a flame (has_lamp leaves the fairy's lamp out of its own rule, so this is its own)
inline bool near_fairy(const float place[3], const std::vector<rt_lights::Lamp>& lamps, float reach = kFairyReach) {
    for (const rt_lights::Lamp& l : lamps) {
        if (l.type != rt_lights::kTypeFairy) continue;
        const float dx = l.place[0] - place[0], dy = l.place[1] - place[1], dz = l.place[2] - place[2];
        if (dx * dx + dy * dy + dz * dz <= reach * reach) return true;
    }
    return false;
}

/// The triangles of a draw, in the world: their area, area-weighted normal sum and centroid, as `add` takes them
struct Surface {
    float area = 0, sum[3]{}, centre[3]{};   // (centre: sum of area * the triangle's centroid, divided by the area by `finish`)
    uint32_t tris = 0;
    bool ccw = true;
    void add(const float* a, const float* b, const float* c) {
        const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};   // (twice the area, by the counter-clockwise winding)
        if (!ccw) n[0] = -n[0], n[1] = -n[1], n[2] = -n[2];
        const float twice = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!std::isfinite(twice)) return;
        tris++;
        area += 0.5f * twice;
        for (int i = 0; i < 3; i++) sum[i] += 0.5f * n[i], centre[i] += 0.5f * twice * (a[i] + b[i] + c[i]) / 3.0f;
    }
    void finish() {
        if (area > 0.0f)
            for (float& x : centre) x /= area;
    }
};

/// A lit glowing draw: its folded colour and surface (rt_emit_spirv.h class solid / dependence solid)
struct PaneDraw {
    float rgb[3]{};
    Surface surface;
    float bound_centre[3]{}, bound_radius = 0;   // (the draw's vertices' bounds in the world: the box's centre, the farthest vertex from it; 0: not known)
    bool textured = true;                        // (a texture channel was taken as 1 in the colour: it is the program's way, and the folded colour says so)
    bool view = false;                           // (the program's colour depends on the view: the colour is the head-on value, rt_emit_eval.h fold_bound; a flat shape is a window)
    uint32_t pieces = 1;                         // (islands of the draw that are this shape: rt_emit_islands.h groups the ones that touch)
    std::shared_ptr<const std::vector<float>> tris;   // (the shape's triangles: rt_emit_islands.h; see Emitter::tris)
    uint32_t tris_dropped = 0;
    float pane_flat = 0.0f;                      // (the most planar of the shape's islands (each of at least kPaneAreaMin): |sum of its area-weighted normals| / its area; the shape's own, grouped, is surface.sum)
    Patch patches[kPatchesMax]{};                // (the shape's islands as rectangles: rt_emit_islands.h, the largest kPatchesMax by area)
    uint32_t n_patches = 0, patches_dropped = 0;
};
/// The programs of the fairy that follows the player (the notebook: 2fd8c7ca964e5a1d, 2e3752b6acfa862a, 47bce1c7f3afec66, 48b1b70072b315bf, in every area, radius 4 to 10
/// cm): her light is the game's lamp of type 100, not a glass
inline bool fairy_program(uint64_t key) {
    return key == 0x2fd8c7ca964e5a1dull || key == 0x2e3752b6acfa862aull || key == 0x47bce1c7f3afec66ull || key == 0x48b1b70072b315bfull;
}
/// The light for a lit glowing draw: a pane (area emitter), a closed glowing object's glass (a sphere over its bounds) or, where it is large, the sphere of the same
/// area at its centroid, or why not. `eye`: the camera (null: no distance test)
inline Verdict make_pane(const PaneDraw& d, const Tuning& t, const float* eye, uint64_t program, Emitter& out) {
    const Surface& sf = d.surface;
    if (!(sf.area >= kGlassAreaMin)) return kShapeArea;
    if (sf.area > kPaneAreaMax) return kShapeLarge;
    if (sf.tris == 0 || sf.tris > kPaneTrisMax) return kShapeTris;
    const float nlen = std::sqrt(sf.sum[0] * sf.sum[0] + sf.sum[1] * sf.sum[1] + sf.sum[2] * sf.sum[2]);
    const bool flat = nlen / sf.area >= kFlat;
    if (flat && sf.area < kPaneAreaMin) return kShapeSmallPane;
    if (!flat && fairy_program(program)) return kShapeFairy;   // (a small closed object is a lantern's glass; the fairy's parts are not)
    const float disc = std::sqrt(sf.area / (4.0f * 3.14159265f));   // (the radius of the sphere of the same area)
    const bool glass = !flat && d.bound_radius > 0.0f && d.bound_radius <= kGlassRadiusMax;
    Emitter e;
    for (int i = 0; i < 3; i++) {
        e.place[i] = glass ? d.bound_centre[i] : sf.centre[i];
        if (!std::isfinite(e.place[i])) return kNoPlace;
    }
    e.kind = glass ? kGlass : flat && d.view ? kWindow : kPane, e.program = program, e.key = key_of(e.place, e.kind);
    out = e;   // (its place and key, for a caller that drops the light a dim draw leaves)
    if (eye) {
        const float dx = e.place[0] - eye[0], dy = e.place[1] - eye[1], dz = e.place[2] - eye[2];
        if (!(dx * dx + dy * dy + dz * dz <= kFarMax * kFarMax)) return kFar;
    }
    float l[3], lmax = 0.0f;
    for (int i = 0; i < 3; i++) {
        l[i] = std::isfinite(d.rgb[i]) ? std::max(d.rgb[i], 0.0f) * t.pane_share : 0.0f;
        lmax = std::max(lmax, l[i]);
    }
    if (!(lmax >= kPaneMin) || !std::isfinite(lmax)) return kDim;
    e.area = sf.area, e.flat = flat, e.textured = d.textured, e.bound = d.bound_radius, e.pieces = d.pieces;
    for (int i = 0; i < 3; i++) e.shown[i] = d.rgb[i];
    if (flat) {
        for (int i = 0; i < 3; i++) e.normal[i] = sf.sum[i] / nlen, e.colour[i] = l[i];
        std::copy(d.patches, d.patches + kPatchesMax, e.patches), e.n_patches = d.n_patches, e.patches_dropped = d.patches_dropped;
        e.tris = d.tris, e.tris_dropped = d.tris_dropped;
        e.flatness = nlen / sf.area;
        e.radius = std::sqrt(sf.area / 3.14159265f);   // (the disc of the same area: the ray's stop)
        e.stop = std::max(e.radius, d.bound_radius);
        // (where the unwindowed E = L A / (d^2 + A) has fallen to cutoff)
        e.range = std::clamp(std::sqrt(std::max(lmax * sf.area / t.cutoff - sf.area, 0.0f)), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
    } else {
        // (a closed object: a sphere of colour C = L A / (4 R^2), whose far field C R^2 is L A / 4 whatever R; R the bounds' radius for a lantern's glass, where it is
        // not smaller than the sphere of the same area, else that one: colour pi L)
        e.radius = glass ? std::max(d.bound_radius, disc) : disc;
        e.stop = glass ? d.bound_radius : 0.0f;
        e.tris = d.tris, e.tris_dropped = d.tris_dropped;
        float cmax = 0.0f;
        for (int i = 0; i < 3; i++) e.colour[i] = 3.14159265f * l[i] * disc * disc / (e.radius * e.radius), cmax = std::max(cmax, e.colour[i]);
        if (cmax > t.colour_max) {
            const float grow = std::sqrt(cmax / t.colour_max);
            e.radius *= grow;
            for (float& c : e.colour) c *= t.colour_max / cmax;
            cmax = t.colour_max;
        }
        e.range = std::clamp(e.radius * std::sqrt(cmax / t.cutoff), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
    }
    out = e;
    return std::isfinite(e.range) && e.range > 0.0f ? kTaken : kNoPlace;
}

/// A game lamp near a place: the bulb's own light, so ours is left out
inline bool has_lamp(const float place[3], const std::vector<rt_lights::Lamp>& lamps, float* distance = nullptr, const rt_lights::Lamp** which = nullptr,
                     float reach = kLampMatch) {
    float best = reach;
    bool found = false;
    for (const rt_lights::Lamp& l : lamps) {
        if (l.type == rt_lights::kTypeFairy || rt_lights::is_volume(l.type)) continue;   // (the fairy goes about; the volume types are not lanterns')
        const float dx = l.place[0] - place[0], dy = l.place[1] - place[1], dz = l.place[2] - place[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > best) continue;
        best = d, found = true;
        if (which) *which = &l;
    }
    if (found && distance) *distance = best;
    return found;
}

/// The counts of the status line, since the last one
struct Stats {
    uint64_t draws = 0, pane_draws = 0, verdicts[kVerdicts]{}, created = 0, merged = 0, aged = 0, cleared = 0, dropped = 0, flame_follows = 0, flames_gone = 0, flame_refused[6]{}, hold_unseen = 0, hold_released = 0, hold_covered = 0, hold_partial = 0, hold_lamp = 0, hold_merged = 0, below_floor = 0, sprites_dropped = 0;   // (flame_refused: a textured additive world sprite the program told no flame, by emit::SpriteAnswer)
    uint64_t window_shapes = 0, window_new = 0, window_refused[kVerdicts]{};   // (the shapes of view-dependent programs' draws: given a light, new, and refused by reason)
};

/// The list: lights by key
class List {
public:
    /// A light from a draw of frame `frame`: kTaken (new, merged with another draw of the frame, or its values carried), or kCapped when the list is full.
    /// `stats` counts the new lights and the merges. `is_new`: set when the light is new
    Verdict note(uint64_t frame, Emitter e, Stats& stats, bool* is_new = nullptr) {
        e.seen = frame;
        if (e.flame && !e.sprite) follow(e, frame, stats);
        const auto it = by_key_.find(e.key);
        if (it == by_key_.end()) {
            if (by_key_.size() >= cap) return kCapped;
            e.frames_drawn = 1;
            by_key_.emplace(e.key, e);
            stats.created++;
            if (is_new) *is_new = true;
            return kTaken;
        }
        Emitter& have = it->second;
        const bool again = have.seen == frame;   // (a second draw of the frame: the stronger stands)
        if (again) stats.merged++;
        if (e.flame) e.moved = std::max(e.moved, have.moved);
        const uint32_t drawn = have.frames_drawn + (again ? 0u : 1u);
        if (!again || strength(e) > strength(have)) have = e;
        have.seen = frame, have.frames_drawn = drawn;
        return kTaken;
    }
    /// The held flame of this program nearest to `place` within `radius` (centres: a flicker moves a flame's mesh by a few decimetres, never by a torch's spacing): its key, and any other held flame of the program
    /// within the radius is let go (the same flame held again each time it was seen from a new anchor, and kept by a game lamp: stacked copies, a hot spot). false: none
    bool claim_held(uint64_t program, const float place[3], float radius, uint64_t* key, uint32_t* merged) {
        const Emitter* best = nullptr;
        float best_d2 = radius * radius;
        for (const auto& kv : by_key_) {
            const Emitter& h = kv.second;
            if (!h.hold || h.program != program) continue;
            const float dx = h.place[0] - place[0], dy = h.place[1] - place[1], dz = h.place[2] - place[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= best_d2 && (!best || h.seen > best->seen || (h.seen == best->seen && d2 < best_d2))) best = &h, best_d2 = std::min(best_d2, d2);
        }
        if (!best) return false;
        *key = best->key;
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            const Emitter& h = it->second;
            const float dx = h.place[0] - place[0], dy = h.place[1] - place[1], dz = h.place[2] - place[2];
            if (h.hold && h.program == program && h.key != *key && dx * dx + dy * dy + dz * dz <= radius * radius) it = by_key_.erase(it), ++*merged;
            else ++it;
        }
        return true;
    }
    /// Every light of the list
    template <class F>
    void for_each(F f) const {
        for (const auto& kv : by_key_) f(kv.second);
    }
    /// Each held flame mesh (hold), for the status
    template <class F>
    void for_each_hold(F f) const {
        for (const auto& kv : by_key_)
            if (kv.second.hold) f(kv.second);
    }
    /// The keys of the held flame meshes (their lane slots are kept in use while they are held)
    template <class F>
    void held_keys(F f) const {
        for (const auto& kv : by_key_)
            if (kv.second.hold) f(kv.first);
    }
    /// The held flame meshes (hold): one whose draw is not made (it is more than a frame behind: the draws come after the passes' hook) is counted unseen; when its place is in view for kHoldAbsent frames with no
    /// draw it is let go (the torch is out, or gone: counted in `hold_released`); out of view it stays, however long; a game lamp where it stood (`confirmed(place)`) keeps it always. `in_view(place)` says whether the camera has the place in its frustum (it does not know what stands in front of it)
    template <class InView, class Confirm>
    void release_held(uint64_t frame, InView in_view, Confirm confirmed, Stats& stats) {
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            Emitter& e = it->second;
            if (!e.hold || frame <= e.seen + 1) {
                if (e.hold) e.absent = 0;
                ++it;
                continue;
            }
            stats.hold_unseen++;
            if (confirmed(e.place)) {   // (the game's own lamp stands where the flame stood: the torch burns, whatever its draw does: culled by distance or by what stands in front of it)
                e.absent = 0, stats.hold_lamp++;
                ++it;
                continue;
            }
            if (in_view(e.place)) {
                if (++e.absent >= kHoldAbsent) {
                    it = by_key_.erase(it);
                    stats.hold_released++;
                    continue;
                }
            } else {
                e.absent = 0;
            }
            ++it;
        }
    }
    /// A flame exists only while its draw is made: one not drawn for kFlameGrace frames fades over kFlameFade more and is let go (counted in `stats.flames_gone`), unless a game lamp (not the fairy's) within
    /// kFlameConfirm CONFIRMS it stands where it was seen (a wall torch is not drawn while it is out of view; its lamp is in the list all the same): then it is kept. The lamp is never the light
    /// A sprite's light exists while its draw is made (ours): a bulb that was drawn in fewer than kAnchorFrames distinct frames and not in this one is a particle's, and is let go at once (counted in stats.sprites_dropped); one drawn in
    /// that many is anchored (a lantern's bulb, a brazier's) and is kept while unseen as before
    void drop_sprites(uint64_t frame, Stats& stats) {
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            const Emitter& e = it->second;
            if (e.kind == kBulb && !e.flame && !e.sprite && !e.hold && e.frames_drawn < kAnchorFrames && frame > e.seen) {
                it = by_key_.erase(it);
                stats.sprites_dropped++;
                continue;
            }
            ++it;
        }
    }
    void age_flames(uint64_t frame, const std::vector<rt_lights::Lamp>& lamps, Stats& stats) {
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            Emitter& e = it->second;
            if (!e.flame) {
                ++it;
                continue;
            }
            if (e.hold) {   // (a held flame mesh is not aged by time: release_held lets it go)
                e.fade = 1.0f, ++it;
                continue;
            }
            const uint64_t age = frame > e.seen ? frame - e.seen : 0;
            e.fade = 1.0f;
            if (e.sprite && age > kFlameGrace) e.tris.reset();   // (a flame not drawn: its quads are gone, the lane is dark; the lane is let go below with the flame)
            if (age > kFlameGrace && !has_lamp(e.place, lamps, nullptr, nullptr, kFlameConfirm)) {
                if (age >= kFlameGrace + kFlameFade) {
                    it = by_key_.erase(it);
                    stats.flames_gone++;
                    continue;
                }
                e.fade = 1.0f - static_cast<float>(age - kFlameGrace) / static_cast<float>(kFlameFade);
            }
            ++it;
        }
    }
    /// A flame of the same mesh and program held within kFlameFollow of this draw's place, not drawn yet this frame, is this flame, moved: its key is taken, its path counted
    void follow(Emitter& e, uint64_t frame, Stats& stats) const {
        const Emitter* best = nullptr;
        float best_d2 = kFlameFollow * kFlameFollow;
        for (const auto& kv : by_key_) {
            const Emitter& h = kv.second;
            if (!h.flame || h.mesh != e.mesh || h.program != e.program || h.seen == frame) continue;
            const float dx = h.place[0] - e.place[0], dy = h.place[1] - e.place[1], dz = h.place[2] - e.place[2], d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= best_d2) best = &h, best_d2 = d2;
        }
        if (!best) return;
        if (best_d2 > 0.02f * 0.02f) e.moved = best->moved + std::sqrt(best_d2), stats.flame_follows++;
        e.key = best->key;
    }
    /// The held flames by program: how many, how many have moved, and the power they send out (pi * the radiance * the sprite's visible area 2 R^2, the colour's peak: scene units times square metres)
    struct FlameRow {
        uint64_t program = 0;
        uint32_t n = 0, moving = 0;
        float power = 0;
    };
    void flame_rows(std::vector<FlameRow>& out) const {
        out.clear();
        for (const auto& kv : by_key_) {
            const Emitter& h = kv.second;
            if (!h.flame) continue;
            FlameRow* row = nullptr;
            for (FlameRow& r : out) row = r.program == h.program ? &r : row;
            if (!row) out.push_back({h.program, 0, 0, 0.0f}), row = &out.back();
            row->n++, row->moving += h.moved > 0.0f ? 1u : 0u, row->power += h.sprite ? h.sprite_power : 3.14159265f * peak(h) * 2.0f * h.drawn_radius * h.drawn_radius;   // (a sprite or mesh: its ranking power, pi x its area x the luminance of its radiance: the stand-in lamp's peak is 0 by design)
        }
        std::sort(out.begin(), out.end(), [](const FlameRow& a, const FlameRow& b) { return a.power > b.power; });
    }
    /// How many held lights are flames, and how many of those have moved
    uint32_t count_flames(uint32_t* moving = nullptr) const {
        uint32_t n = 0, m = 0;
        for (const auto& kv : by_key_) n += kv.second.flame ? 1u : 0u, m += kv.second.flame && kv.second.moved > 0.0f ? 1u : 0u;
        if (moving) *moving = m;
        return n;
    }
    /// With `keep` > 0: lights not drawn for more than `keep` frames go; returns how many
    uint32_t age(uint64_t frame, uint32_t keep) {
        if (!keep) return 0;
        uint32_t gone = 0;
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            if (frame > it->second.seen && frame - it->second.seen > keep) it = by_key_.erase(it), gone++;
            else ++it;
        }
        return gone;
    }
    /// A light a draw now gives no colour (the time of day turned it off): gone; whether there was one
    bool drop(uint64_t key) { return by_key_.erase(key) != 0; }
    /// The emission guide is switched off (emitguide=0): the lights measured on it are let go; the number
    size_t drop_guided() {
        size_t n = 0;
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            if (it->second.guided) it = by_key_.erase(it), n++;
            else ++it;
        }
        return n;
    }
    /// The material slot of the draw that made the lights `keys` (the scene knows it after the draw): the emissive list reads that slot's record
    void set_slot(const uint64_t* keys, uint32_t n, uint32_t slot, bool has_record, bool estimate) {
        for (uint32_t i = 0; i < n; i++)
            if (const auto it = by_key_.find(keys[i]); it != by_key_.end()) it->second.slot = slot, it->second.slot_has_record = has_record, it->second.slot_estimate = estimate;
    }
    /// The brightest held bulb (not a flame) whose place lies within `reach` of `place`: a lantern's bulb inside the glass drawn now: its power is folded into the glass's record. false: none
    bool bulb_near(const float place[3], float reach, float radiance[3], float* radius) const {
        const Emitter* best = nullptr;
        for (const auto& kv : by_key_) {
            const Emitter& b = kv.second;
            if (b.kind != kBulb || b.flame || !(b.drawn_radius > 0.0f)) continue;
            const float dx = b.place[0] - place[0], dy = b.place[1] - place[1], dz = b.place[2] - place[2];
            if (!(dx * dx + dy * dy + dz * dz <= reach * reach)) continue;
            const float peak_b = std::max({b.radiance[0], b.radiance[1], b.radiance[2]});
            if (!best || peak_b > std::max({best->radiance[0], best->radiance[1], best->radiance[2]})) best = &b;
        }
        if (!best) return false;
        for (int c = 0; c < 3; c++) radiance[c] = best->radiance[c];
        *radius = best->drawn_radius;
        return true;
    }
    /// The panes (windows and flat glowing surfaces) go, the lights of the other kinds stay: `islandgap=` changed, the groups are made again from their draws; how many went
    uint32_t drop_panes() {
        uint32_t gone = 0;
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            if (is_pane(it->second)) it = by_key_.erase(it), gone++;
            else ++it;
        }
        return gone;
    }
    /// Another area: every light goes; returns how many
    uint32_t clear() {
        const uint32_t n = static_cast<uint32_t>(by_key_.size());
        by_key_.clear();
        return n;
    }
    size_t size() const { return by_key_.size(); }
    /// How many held lights are of a kind
    uint32_t count_kind(uint32_t kind) const {
        uint32_t n = 0;
        for (const auto& kv : by_key_) n += kv.second.kind == kind ? 1u : 0u;
        return n;
    }
    /// The brightest light (by its peak colour), null for an empty list
    const Emitter* brightest() const {
        const Emitter* best = nullptr;
        for (const auto& kv : by_key_)
            if (!best || peak(kv.second) > peak(*best)) best = &kv.second;
        return best;
    }
    /// Every held light with what becomes of it (rows by key: nothing of the camera in them): entered in the grid, or a game lamp (`lamps`) is near a bulb or a glass, or merged. A bulb
    /// inside a glass's bounds stands for its lantern: the glass is merged into it and the bulb's ray stops outside the glass; two glasses of one place are one (the stronger stands)
    Rank rank(const std::vector<rt_lights::Lamp>& lamps, std::vector<Row>& rows) const {
        rows.clear();
        rows.reserve(by_key_.size());
        for (const auto& kv : by_key_) rows.push_back({kv.second, 0.0f, Fate::kGiven});
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.e.key < b.e.key; });
        merge_glass(rows);
        Rank r;
        for (Row& row : rows) {
            Emitter& e = row.e;
            row.strength = peak(e) * weight(e);
            if (e.absorbed) row.fate = Fate::kMerged, r.merged++;
            else if (e.flame && e.particle && near_fairy(e.place, lamps)) row.fate = Fate::kLamp, r.lamped++;   // (Navi's own system)
            else if ((e.kind == kBulb || e.kind == kGlass) && !(e.flame && flames_beside_lamps) && has_lamp(e.place, lamps, nullptr, nullptr, e.kind == kGlass ? std::max(kLampMatch, e.stop) : kLampMatch))
                row.fate = Fate::kLamp, r.lamped++;
            else r.given++;
        }
        return r;
    }
    /// The lights the grid is made of (rank's given ones)
    void eligible(const std::vector<rt_lights::Lamp>& lamps, std::vector<Emitter>& out, Rank* info = nullptr) const {
        std::vector<Row> rows;
        const Rank r = rank(lamps, rows);
        if (info) *info = r;
        out.clear();
        for (const Row& row : rows)
            if (row.fate == Fate::kGiven) {
                out.push_back(row.e);
                Emitter& e = out.back();
                if (e.flame && e.fade < 1.0f)   // (a flame whose draw stopped fades: its value and its stand-in colour)
                    for (int c = 0; c < 3; c++) e.colour[c] *= e.fade, e.radiance[c] *= e.fade, e.record[c] *= e.fade;
            }
    }

    bool flames_beside_lamps = false;   // (the path mode does not use the game's lamps: a flame next to one is kept; `flamelamp=1` of the control file or the mode)
    uint32_t cap = kCap;   // (the lights the list holds: the grid's capacity, set once)

private:
    /// Glass and bulbs of one lantern (rows sorted by key): a bulb whose centre lies inside a glass's bounds (kInsideSlack outside it) stands for the lantern, its ray stops
    /// outside the glass, the glass is merged into it; of two glasses within a quarter of the larger's bounds the stronger stands
    static void merge_glass(std::vector<Row>& rows) {
        for (Row& g : rows) {
            if (g.e.kind != kGlass || g.e.absorbed) continue;
            for (Row& b : rows) {
                if (b.e.kind != kBulb || b.e.absorbed) continue;
                const float dx = b.e.place[0] - g.e.place[0], dy = b.e.place[1] - g.e.place[1], dz = b.e.place[2] - g.e.place[2];
                const float reach = g.e.bound + kInsideSlack;
                if (!(dx * dx + dy * dy + dz * dz <= reach * reach)) continue;
                b.e.stop = std::max(b.e.stop, g.e.bound);
                g.e.absorbed = g.e.absorbed ? g.e.absorbed : b.e.key;
                if (g.e.tris && !g.e.withheld && !b.e.glass_tris) {
                    b.e.glass_tris = g.e.tris, b.e.glass_slot = g.e.slot, b.e.glass_has_record = g.e.slot_has_record, b.e.glass_area = g.e.area, b.e.glass_estimate = g.e.slot_estimate;
                    for (int c = 0; c < 3; c++) b.e.glass_record[c] = g.e.record[c];
                }
            }
        }
        for (Row& a : rows) {
            if (!(a.e.kind == kGlass || is_pane(a.e)) || a.e.absorbed) continue;
            for (Row& b : rows) {
                if (&a == &b || b.e.kind != a.e.kind || b.e.absorbed) continue;   // (a window's two layers, its glass and the inner one, are one light too: the stronger stands)
                const float dx = b.e.place[0] - a.e.place[0], dy = b.e.place[1] - a.e.place[1], dz = b.e.place[2] - a.e.place[2];
                const float near_by = 0.25f * std::max(a.e.bound, b.e.bound);
                if (!(dx * dx + dy * dy + dz * dz <= near_by * near_by)) continue;
                const bool a_wins = strength(a.e) != strength(b.e) ? strength(a.e) > strength(b.e) : a.e.key < b.e.key;
                (a_wins ? b : a).e.absorbed = (a_wins ? a : b).e.key;
                if (!a_wins) break;
            }
        }
    }
    std::unordered_map<uint64_t, Emitter> by_key_;
};

/// Whether the camera's step is another place (a warp, a loading into another area) or the scene was away for a loading screen's length
inline bool area_changed(const float eye[3], const float last_eye[3], uint64_t frame, uint64_t last_frame) {
    if (last_frame != 0 && frame > last_frame + kGap) return true;
    const float dx = eye[0] - last_eye[0], dy = eye[1] - last_eye[1], dz = eye[2] - last_eye[2];
    return !(dx * dx + dy * dy + dz * dz <= kJump * kJump);
}

/// The mark's kind in the Lamps picture (rt_show_lamps.comp): 1 a bulb, 2 a pane, 3 a glass, 4 a window (0 is a game lamp's: the record's quad is the game's own there)
inline uint32_t marker_kind(const Emitter& e) { return e.kind == kBulb ? 1u : e.kind == kPane ? 2u : e.kind == kWindow ? 4u : 3u; }
/// The record the passes read for a light: a sphere of the light's radius and range, marked as ours (GpuLight::origin)
inline rt_lights::GpuLight gpu_light(const Emitter& e) {
    rt_lights::GpuLight g{};
    for (int i = 0; i < 3; i++) g.position[i] = e.place[i], g.colour[i] = e.colour[i];
    g.type = is_pane(e) && e.flat ? rt_lights::kTypeArea : rt_lights::kTypeSphere;
    g.inv_range = 1.0f / e.range, g.inv_radius = 1.0f / e.radius, g.origin = rt_lights::kOriginEmitter;
    if (g.type == rt_lights::kTypeArea) {
        for (int i = 0; i < 3; i++) g.direction[i] = e.normal[i];
        g.quad[0] = e.area;
    }
    g.quad[1] = e.stop, g.quad[2] = static_cast<float>(marker_kind(e));   // (a sphere or an area reads neither: the Lamps picture's stop and mark)
    return g;
}

}  // namespace mkwvk::rt_emitters
