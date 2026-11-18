// The path-traced mode's pure rules (vk_rt_path.cpp, shaders/rt_pt.comp, rt_pt_median.comp, rt_pt_luma.comp, docs/ray-tracing.md, Path-traced mode; design: work/rt/research/design-path-traced-mode.md).
// Ours, not #727's. Nothing of Vulkan here, so that tests/test_rt_pt.py can build and run them without the game. The shaders have the same arithmetic written the same way.
//
// RX_VK_RT bit 64 turns the mode on; RX_VK_RT_PT chooses what it does: `probe` (P0: measurements only: the coverage of the guides by pixel, the factor between the game's light values and the
// picture's, whether the fog is in the lit shaders or in the composite, the environment cube, views to take pictures of) or `sun` (P1: the first picture: primary visibility from the guides, the
// sun with a shadow ray, the sky, accumulated while the camera stands, shown in place of the game's lighting for the covered pixels at the fog's composite). Unset with the bit: `sun`.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "rt_guide_policy.h"

namespace mkwvk::rt_pt {

constexpr int kBit = 64;   // (RX_VK_RT: the path-traced mode)

enum class Mode : uint8_t { kOff, kProbe, kSun };
/// RX_VK_RT_PT: probe, sun; off / 0 turn it off; unset or anything else: the picture (sun)
inline Mode mode_from(const char* text) {
    if (text && !std::strcmp(text, "probe")) return Mode::kProbe;
    if (text && (!std::strcmp(text, "off") || !std::strcmp(text, "0"))) return Mode::kOff;
    return Mode::kSun;
}
inline const char* mode_name(Mode m) { return m == Mode::kProbe ? "probe" : m == Mode::kSun ? "sun" : "off"; }

/// The views (written over the scene's colour for the covered pixels; the game's exposure and tone map run over them: the values are raised to 2.2 first, as the guide views are)
enum class View : uint8_t { kNone, kCover, kRatio, kAlbedoSun, kSky, kVisible, kDiffuse, kSpecular, kDistance, kSpecAlbedo, kDiffAlbedo, kMotion, kHistory, kValid, kFilteredDiffuse, kFilteredSpecular, kSun, kLate, kEmitDirect, kEmitFull, kVolume, kReflection, kReflHit };   // (the last four are the denoiser's: rt_pd_policy.h view_of)
inline constexpr int kViews = 23;
inline View view_from(const char* name) {
    static const char* const names[] = {"none", "cover", "ratio", "albedosun", "sky", "visible", "diffuse", "specular", "distance", "specalbedo", "diffalbedo", "motion", "history", "valid", "fdiffuse", "fspecular", "sun", "late", "emitdirect", "emitfull", "volume", "reflection", "reflhit"};
    if (name)
        for (int i = 0; i < kViews; i++)
            if (!std::strcmp(name, names[i])) return static_cast<View>(i);
    return View::kNone;
}

// ---- the accumulation image: kPlanes planes of the scene's width side by side (x + plane * width) ------------------------------------------------------------------------------------
// The signals a denoiser takes (P5): this frame's samples, not accumulated, in the planes kPlaneDiffuse and kPlaneSpecular: the diffuse irradiance (the albedo taken out: radiance = albedo * it), the specular light
// divided by the specular albedo (the split-sum fit of the BRDF's integral, F0 A + B), each with its hit distance in the alpha (metres; kNoHit where the ray met nothing or there was none). With the guides'
// albedo and normal and roughness and the depth they are the inputs of a denoiser (NRD's, DLSS-RR's, FSR Ray Regeneration's).
/// The Path tracing: glow strength row's steps (opts.rt_pt_glow): 0.5, 1, 2, 4, 6, 8, 12, 16; default 4 (index 3) until the owner has judged it
/// The path's depth by the Path tracing: bounces row's steps (opts.rt_pt_depth): 1, 2, 3, 4, 6, 8, default 2; `depth=` wins when written (word > 0)
inline int depth_of(int word, int step) {
    static const int v[6] = {1, 2, 3, 4, 6, 8};
    return word > 0 ? word : v[step < 0 ? 0 : step > 5 ? 5 : step];
}
inline float bounce_strength(int step) {
    static const float v[6] = {1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f};
    return v[step < 0 ? 0 : step > 5 ? 5 : step];
}
inline float glow_strength(int step) {
    static const float v[8] = {0.5f, 1.0f, 2.0f, 4.0f, 6.0f, 8.0f, 12.0f, 16.0f};
    return v[step < 0 ? 0 : step > 7 ? 7 : step];
}
inline constexpr int kHistLayers = 12;   // (the sun's history image: layers by the run's parity; the emitters' direct light's histories will take the rest)
inline constexpr int kPlaneColour = 0, kPlaneSurface = 1, kPlaneFlags = 2, kPlaneDiffuse = 3, kPlaneSpecular = 4, kPlaneStampB = 5, kPlanes = 6;   // (the surface stamps, kPlaneSurface and kPlaneStampB, alternate with the frame: this frame's in one, the frame before's in the other)
inline constexpr float kNoHit = 1000.0f;

// ---- the indirect light at a lower resolution ------------------------------------------------------------------------------------------------------------------------------------------------
/// The scale in use: the live word if it was given, else the Graphics tab's row (0 Full, 1 Half, 2 Quarter: 1, 2, 4 a side)
/// The roughness below which a surface gets the mode's own specular ray: the word's, else the menu's Reflections: max roughness row (Low 0.2, Medium 0.35, High 0.5, Max 1.0: vk_rt_refl.cpp apply_menu's limits), so that the row
/// holds for the mode's ray as it does for the lookup's (the default was a fixed 0.4 whatever the row said)
inline float spec_rough_of(float word, int row) {
    static const float rows[4] = {0.2f, 0.35f, 0.5f, 1.0f};
    return word >= 0.0f ? word : rows[row < 0 ? 0 : row > 3 ? 3 : row];
}
inline int scale_of(int word, int row) { return word == 1 || word == 2 || word == 4 ? word : (row <= 0 ? 1 : row == 1 ? 2 : 4); }
/// The scaled picture's size: rounded up
inline uint32_t scaled_extent(uint32_t full, int scale) { return (full + static_cast<uint32_t>(scale) - 1) / static_cast<uint32_t>(scale); }
/// The sample pixel of a block of scale x scale pixels in a frame, as an offset in the block: the block's centre-most pixel, or with jitter an R2 low-discrepancy order through the block by frame
inline void sample_offset(int scale, uint64_t frame, bool jitter, int out[2]) {
    if (scale <= 1) return void(out[0] = out[1] = 0);
    if (!jitter) return void(out[0] = out[1] = scale / 2);
    const double a = std::fmod(0.5 + static_cast<double>(frame % 1024) * 0.7548776662466927, 1.0), b = std::fmod(0.5 + static_cast<double>(frame % 1024) * 0.5698402909980532, 1.0);
    out[0] = std::min(static_cast<int>(a * scale), scale - 1), out[1] = std::min(static_cast<int>(b * scale), scale - 1);
}
/// Where the sample sits against the scaled pixel's centre, in scaled pixels (x right, y down): what the plug-in is told as the jitter of its pixel, added to the game's own (rt_nrd_policy.h jitter_pixels)
inline void offset_jitter(int scale, const int off[2], float out[2]) {
    out[0] = (static_cast<float>(off[0]) + 0.5f - 0.5f * static_cast<float>(scale)) / static_cast<float>(scale);
    out[1] = (static_cast<float>(off[1]) + 0.5f - 0.5f * static_cast<float>(scale)) / static_cast<float>(scale);
}

// ---- the live words (RX_VK_RT_PT_CTL, read once a frame; the same names are the environment's at the start: RX_VK_RT_PT_<WORD>) ----------------------------------------------------------
/// The cut-outs' test of a class of rays. exact: the baked bits, and in the build with the exact test the game's texture where the exact rows are; bits: the baked bits alone; none: the ray is opaque to a cut-out
enum class AlphaMode : uint8_t { kExact, kBits, kNone };
inline const char* alpha_name(AlphaMode m) {
    static const char* const t[] = {"exact", "bits", "none"};
    return t[static_cast<int>(m)];
}
inline bool alpha_from(const char* v, AlphaMode& m) {
    if (!std::strcmp(v, "exact")) m = AlphaMode::kExact;
    else if (!std::strcmp(v, "bits")) m = AlphaMode::kBits;
    else if (!std::strcmp(v, "none")) m = AlphaMode::kNone;
    else return false;
    return true;
}
struct Live {
    Mode mode = Mode::kSun;
    View view = View::kNone;
    float sun = 1.0f;          // (the sun's gain, on top of the factor)
    float sky = 1.0f;          // (the sky's gain)
    float factor = 0.0f;       // (the game's light values to the picture's units: 0 the measured one, else this)
    float calpct = 0.25f;      // (the share of the sunlit pixels' ratios that lies below the factor the mode uses: the pixels hold the ambient and the highlights too, so the ratio's median is high)
    float sky_level = 2.0f;    // (the cube's level the sky is sampled at)
    float sky_color[3] = {0.0f, 0.0f, 0.0f};   // (the sky's radiance where the cube cannot be had and the game's ambient colour is no use; 0: the game's ambient colour)
    float cone_deg = 0.27f;    // (the sun's disc, half angle)
    int cap = 1024;            // (the accumulation's longest memory, frames)
    int settle = 2;            // (frames the camera must have stood before the picture shows)
    int log_frames = 60;       // (frames a line is logged every frame for, from the first the mode runs)
    bool reset = false;        // (a request: the accumulation restarts once)
    // P2: the lights
    bool lights = false;       // (the grid's lights and the game's lamps, by a reservoir with a shadow ray)
    int cands = 4;             // (the reservoir's candidates, 1..8)
    float light_gain = 1.0f;   // (the lights' gain, on top of their units)
    // P3: the bounce
    bool bounce = true;        // (the sky term's ray, where it meets a surface, brings that surface's light)
    float bounce_gain = -1.0f; // (bouncegain=<x>: the bounce light's gain, which wins over the Path tracing: bounce light strength row's when written; -1: the row's)
    float bounce_ambient = 0.0f;   // (the share of the sky's ambient a bounce hit has besides the sun and the lights: 0 none)
    int hit = 1;               // (the hit's colour from the game's textures: 0 off, 1 on, 2 on without the one-texture guess; needs RX_VK_RT_HIT=1)
    int hit_steps = 128;
    float hit_lod = 0.0f;
    // P4: the further bounces and the specular ray
    int depth = 0;             // (depth=<1-8>: the bounces a path may have: 1 is P3's one; 2 and more by a Russian roulette; wins over the Path tracing: bounces row's when written; 0: the row's, default 2)
    float rr_min = 0.1f;       // (the Russian roulette's least chance of a path going on, 0.02..1)
    bool spec = true;          // (one ray for the highlight's sky and surfaces on the smooth surfaces)
    float spec_rough = -1.0f;   // (specrough=<0..1>: the roughness below which a surface gets the mode's own specular ray; unset (-1): the Reflections: max roughness row's limit, spec_rough_of)
    bool late_copy = true;     // (latecopy=0|1: the late draws' change of a covered pixel's colour (a decal, a glow, a shadow, a particle) is taken over into the mode's colour: the scene's colour before the first late draw is kept and compared)
    bool mat_occ = true;       // (matocc=0|1: the game's own ambient occlusion, the red of its light mask at the pixel, multiplies the light that arrives by the sky and by bounces: the game's lit programs multiply their ambient by it, which the mode replaced)
    bool water_light = true;   // (waterlight=0|1: the water draws with its patched variant (its own game lighting made zero: the baked ambient, the sun, the light list, the diffuse scale) while the mode shows and the row says the mode's; 0: the game's own program)
    bool late_guide = true;    // (lateguide=0|1: a guided draw after the late copy no longer turns the frame's rule off: the copy is taken again at the next late draw (up to six times a frame) and a pixel whose albedo guide differs from the copy's was painted by a guided draw after it and is left to the mode; 0: the old rule, the frame is left as it is)
    int late_surface = 2;      // (latesurface=0|1|2: 0 the old rule for every late draw; 1 the decals; 2 (default) the depth-writing alpha layers too (terrain blends, cards, translucent surfaces): a pixel a surface layer painted (a blended lit draw that paints over the depth: a decal, a terrain blend) takes the late layers' change as a ratio, M x final / before, not as the difference added: the layer's game lighting is not carried over; 0: the old rule for every late draw)
    bool late_keep = false;    // (latekeep=1: a pixel a blended draw of a lit program touched after the face keeps the game's colour: its guide is taken out)
    // the game's fog volume for the mode's secondary rays (ours, docs/ray-tracing.md, The fog volume): the composite 1a7482c0ec9991ea takes the beams from two 3D textures of the camera's frustum; the bounce and
    // sky rays gather them too, from a world-space store of ours (rt_volume.glsl). Off until a run has shown what it gives
    int volume = 0;            // (volume=0|1|2: 1 the bounce and sky rays gather the in-scatter and are attenuated by the extinction, from a path vertex on; 2 the emitters' shadow rays are attenuated too)
    int vol_steps = 5;         // (volsteps=<1..16>: the steps of a ray's march)
    float vol_gain = 1.0f;     // (volgain=<x>: the in-scatter's gain)
    bool vol_hit = false;      // (volhit=0|1: a specular ray's hit is lit like a primary pixel by the fog volume too: one more ray from the hit)
    bool vol_cal = false;      // (volcal=0|1: the store's in-scatter is scaled by the factor the calibration measured against the composite, smoothed over frames and applied only while the ratio is tight and the same at every depth)
    bool vol_store = true;     // (volstore=0|1: 0 the froxels of this frame alone: no light from beyond the frustum)
    float vol_cell = 0.5f;     // (volcell=<metres>: the finest level's cell; the others 4 and 16 times it)
    int layer_guides = 2;  // (layerguides=0|1|2: a surface layer of class 1 (terrain blend, decal) stores into the real guides, over the surface under it; 2: the depth-writing alpha layers of class 2 too (Link's eyes, lashes, hair cards: the eye was a dark hole outdoors at night, the socket under it lit); 0: into the marker alone, as before)
    int terrain_alb = 1;       // (terrainalb=0|1|2: the harmonics' ground programs' albedo guide: 0 as the program stored it, 1 (default) its luminance with the hue of the game's own colour at the pixel, 2 its luminance alone: rt_pt_albedo.comp)
    float pixhist_x = -1.0f, pixhist_y = -1.0f;   // (pixhist=x,y[,frames]: the pixel history probe: fractions of the picture; the draws that changed that pixel's colour in the scene, in order, in the next frames (3 by default): vk_rt_path.cpp, docs/ray-tracing.md)
    bool pix_glass = false;                       // (`glassdraw=x,y`: the pixel history's report picks the glass: see above)
    int pixhist_frames = 0;                       // (the frames asked for, consumed when the probe starts)
    float probe_x = -1.0f, probe_y = -1.0f;   // (probepixel=x,y, fractions of the picture's width and height (0 to 1): the status line says what the guides hold at that pixel, and the game's own colour there; -1 off)
    int late_probe = 0;        // (lateprobe=<frames>: the late probe logs the next frames: the draws before the fog's composite that write colour and store no guides; consumed when read)
    // the materials' own emission (the glow of a surface the light lands on: emission=1, the default)
    bool emission = true;      // (emission=0|1: a path that lands on a glowing surface takes its glow, and a covered pixel that shows one has it: rt_scene_emission.comp's record, the mean of the glow)
    float emis_clamp = 200.0f; // (emisclamp=<luminance>: the most one hit or pixel adds: a firefly's cap, generous)
    bool refl_skip = true;     // (reflskip=0|1: a lit draw whose pixels the mode covers (it stores guides) does not trace its reflection while the mode is on and shown: the mode overwrites them)
    bool emit_guide = true;     // (ours: emitguide=0|1: the emission guide's contribution (the pixels, the lights measured on it); 0: the patched modules store it and the mode ignores it, live)
    bool pane_twin = false;    // (ours: panetwin=0|1: a window pane's rays cross the pane's own surface and its twins (the depth pre-pass model of the glass, its lattice, its frame) and end 5 cm out, the sun's from the far face 2 cm; off: the ends 30 cm out, as before. Not tried in the game yet)
    bool emit_sample = true;   // (emitsample=0|1: step 4: at the primary surface and at each bounce hit, one shadow ray to a point of an emissive light's real triangles, chosen by a reservoir of emitcands candidates of the cell's lights; with emission=1)
    int emit_cands = 8;        // (emitcands=<1-16>: the cell's emissive list holds at most 8 lights: with 8 or more the reservoir takes all of them and is exact)
    bool emis_tint = false;    // (emistint=0|1: a tinted record (alpha 2: #727's sheen writer, the rupees' program and Link's gear) is shown, picked up and sampled as emission: off, it is a reflection term the mode's own specular stands for)
    bool bright_log = true;    // (brightlog=0|1: the programs of the bright covered pixels with no emission record, by instance: the scene keeps what each instance is made from while on)
    float emit_gain = 0.0f;    // (emitgain=<x>: the glow strength, the light the emitters cast (the sampled light and the emission met at hits), not what their own pixel shows; 0: the Path tracing: glow strength row's value, which this word wins over when written)
    bool emit_full = true;     // (emitfull=0|1: the emitters' direct light at the pixel is a full-size term of the full-size pass, kept per pixel across frames outside the denoiser; 0: the half-size pass's primary vertex samples it, as before)
    int emit_acc = 32;         // (emitacc=<frames>: the full-size term's diffuse history)
    int emit_reuse = 20;       // (emitreuse=<frames>: the light a pixel kept in the frame before, when it was lit, weighs 1 + this many frames (at most) of its target in this frame's choice among the cell's lights; 0: no reuse)
    bool emit_anim = true;     // (emitanim=0|1: the emitters' history is scaled, per channel, by the change of the lights' emission sum before this frame's sample is blended in (a flame's flicker shows in the frame, a light that goes out does not fade over the history's length), and cut short where the geometry sum changed by a fifth (a light or the pixel moved); 0: the history is a plain mean)
    bool hist_bilinear = true; // (histfetch=bilinear|nearest: the per-pixel histories are fetched bilinearly at the exact place of the frame before, each tap weighed by its validity; nearest: the texel the place falls in, which jumped to a neighbour by turns under the game's jitter)
    int emit_hl = 6;           // (emithl=<frames>: the full-size term's highlight history, standing: none where the pixel moved a third of a texel, the highlight moves with the eye)
    float emit_cut = 0.0f;     // (emitcut=<x>: a light whose target (luminance x area x cosines over distance squared plus area) is under this is not a candidate)
    bool emis_measure = true;  // (emismeasure=0|1: the game's own colour at the pixels of a glowing slot is measured into a running mean per slot: what a path that lands on a slot of alpha 3 (a glowing class with no mean of its own) takes)
    float emis_gain = 1.0f;    // (emisgain=<x>: the emission record's gain)
    float emis_pattern = 2.0f; // (emispattern=<x>: a pixel's own emission is the mean times the game's colour over the mean, at most this many times: a stained glass keeps its pattern; 0: the flat mean)
    // the lights' relative cut and floor (the deferred way's, rt_di_policy.h), default off
    float light_cut = 0.0f;    // (lightcut=<share>: a kept light weighing under this share of the pixel's lights' weight is traced by chance, its share over the cut; the deferred way's are 0.02 to 0.10)
    float light_floor = 0.0f;  // (lightfloor=<share>: a pixel whose lights weigh under this share of its own colour's luminance takes none and traces none; the deferred way's is 0.005)
    // the indirect light at a lower resolution (denoise=2 only): a scale of 1, 2 or 4 a side
    int ptscale = 0;           // (ptscale=1|2|4; 0: the row's value, opts.rt_pt_scale)
    bool ptjitter = false;     // (ptjitter=1: the sample pixel of a block moves through it by frame, and the plug-in is told)
    int sunacc = 0;            // (sunacc=<frames>, 0 by default: this frame's sample alone, which the game's own upscaler (FSR 4, DLSS) averages itself; with a number the sun's direct light, at full size, is kept per pixel across frames, through the motion vectors, a running mean of at most this many frames (6 where the pixel moved a texel; none under a skinned caster's shadow, nor right after one); 0 or 1: this frame's alone)
    // the cost levers: the cut-outs' test of the bounce's rays, the specular ray's, and the depth from which a hit is flat
    int sun_cards = 0;                            // (suncards=both|cascade|visible|offscreen: which instances the mode's rays meet: 0 both (the mask 0x9f: the camera's cards, kFoliage 0x10, and the cascades', kCascade 0x08 with kCaster), 1 cascade (kFoliage out: the game's shadow map holds only the cascades'), 3 offscreen (the mask of visible, and a second ray of the shadow-only classes 0x88 for a ray that reached the sky, counted only where its hit lies outside what the camera shows), 2 visible (neither the cascades' cards, 0x08, nor the remembered casters, 0x80: the mask without 0x88; what the camera draws stays). camera (the camera's cards only) cannot be a mask: the cascades' cards carry 0x88, which a 0x97 ray still meets by its 0x80)
    int sun_alpha = 0;                            // (sunalpha=exact|bits: the sun's ray, the lights' primary shadow ray and a pane's: the game's texture for a cut-out's candidate where the exact rows are (0), or the baked bits alone (1))
    AlphaMode bounce_alpha = AlphaMode::kBits;    // (bouncealpha: the diffuse bounce's rays at every depth and the shadow rays cast from their hits; bits: the baked bits, the way they were; exact: the texture too: costly)
    AlphaMode spec_alpha = AlphaMode::kBits;      // (specalpha: the specular ray and the shadow rays from its hit)
    int flat_from = 0;                            // (flatfrom: the bounce depth from which a hit takes the instance's mean albedo, no texture work; 1 the first hit, 0 never)
    // the per-pixel reset: a pixel whose surface changed against the accumulated one starts again
    bool movers = true;        // (on: a pixel whose distance, normal or albedo changed restarts; its neighbours and a pixel whose game colour changed keep a short history)
    int move_keep = 8;         // (frames a neighbour of a mover, or a pixel whose game colour changed, keeps at most)
    float move_luma = 0.35f;   // (the change of the game's own lit luma, as a share, that shortens a pixel's history)
    float move_dist = 0.01f;   // (the change of the distance to the eye, as a share, that is another surface)
    float motion_dist = 0.03f; // (D0: the distance's tolerance, as a share, where a pixel is looked for in the frame before: a slanted surface changes within a texel)
};
/// Whole-line word parser shared by the environment and the control file: name=value
inline bool live_word(Live& l, const char* w) {
    const auto value = [&](const char* name) -> const char* {
        const size_t n = std::strlen(name);
        return !std::strncmp(w, name, n) && w[n] == '=' ? w + n + 1 : nullptr;
    };
    const auto num = [](const char* v, float lo, float hi, float otherwise) {
        const double d = std::atof(v);
        return d >= lo && d <= hi ? static_cast<float>(d) : otherwise;
    };
    const char* v;
    if (!std::strcmp(w, "probe")) l.mode = Mode::kProbe;
    else if (!std::strcmp(w, "sun")) l.mode = Mode::kSun;
    else if (!std::strcmp(w, "off")) l.mode = Mode::kOff;
    else if (!std::strcmp(w, "reset")) l.reset = true;
    else if ((v = value("view"))) l.view = view_from(v);
    else if ((v = value("sungain"))) l.sun = num(v, 0.0f, 1000.0f, l.sun);
    else if ((v = value("sky"))) l.sky = num(v, 0.0f, 1000.0f, l.sky);
    else if ((v = value("factor"))) l.factor = num(v, 0.0f, 1e6f, l.factor);
    else if ((v = value("calpct"))) l.calpct = num(v, 0.0f, 1.0f, l.calpct);
    else if ((v = value("skylevel"))) l.sky_level = num(v, 0.0f, 8.0f, l.sky_level);
    else if ((v = value("skycolor"))) {
        float c[3];
        if (std::sscanf(v, "%f,%f,%f", &c[0], &c[1], &c[2]) == 3) std::memcpy(l.sky_color, c, sizeof c);
    } else if ((v = value("cone"))) l.cone_deg = num(v, 0.0f, 10.0f, l.cone_deg);
    else if ((v = value("lights"))) l.lights = std::atoi(v) != 0;
    else if ((v = value("cands"))) l.cands = std::min(std::max(std::atoi(v), 1), 8);
    else if ((v = value("lightgain"))) l.light_gain = num(v, 0.0f, 1000.0f, l.light_gain);
    else if ((v = value("bounce"))) l.bounce = std::atoi(v) != 0;
    else if ((v = value("bouncegain"))) l.bounce_gain = num(v, 0.0f, 1000.0f, l.bounce_gain);
    else if ((v = value("bounceamb"))) l.bounce_ambient = num(v, 0.0f, 100.0f, l.bounce_ambient);
    else if ((v = value("hit"))) l.hit = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("hitsteps"))) l.hit_steps = std::min(std::max(std::atoi(v), 0), 128);
    else if ((v = value("hitlod"))) l.hit_lod = num(v, -4.0f, 8.0f, l.hit_lod);
    else if ((v = value("latecopy"))) l.late_copy = std::atoi(v) != 0;
    else if ((v = value("matocc"))) l.mat_occ = std::atoi(v) != 0;
    else if ((v = value("waterlight"))) l.water_light = std::atoi(v) != 0;
    else if ((v = value("lateguide"))) l.late_guide = std::atoi(v) != 0;
    else if ((v = value("latesurface"))) l.late_surface = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("latekeep"))) l.late_keep = std::atoi(v) != 0;
    else if ((v = value("probepixel"))) {
        float xy[2];
        if (std::sscanf(v, "%f,%f", &xy[0], &xy[1]) == 2 && xy[0] >= 0.0f && xy[0] <= 1.0f && xy[1] >= 0.0f && xy[1] <= 1.0f) l.probe_x = xy[0], l.probe_y = xy[1];
        else l.probe_x = l.probe_y = -1.0f;
    } else if ((v = value("glassdraw"))) {   // (ours: the draw pick: a pixel history of 3 frames at x,y whose report adds the geometry of the last lit draw before the fog that changed the pixel to the glass set, vk_rt_glass.h pick_draw)
        float xy[2];
        if (std::sscanf(v, "%f,%f", &xy[0], &xy[1]) == 2 && xy[0] >= 0.0f && xy[0] <= 1.0f && xy[1] >= 0.0f && xy[1] <= 1.0f) l.pixhist_x = xy[0], l.pixhist_y = xy[1], l.pixhist_frames = 3, l.pix_glass = true;
    } else if ((v = value("pixhist"))) {
        float xy[2];
        int frames = 3;
        const int got = std::sscanf(v, "%f,%f,%d", &xy[0], &xy[1], &frames);
        if (got >= 2 && xy[0] >= 0.0f && xy[0] <= 1.0f && xy[1] >= 0.0f && xy[1] <= 1.0f) l.pixhist_x = xy[0], l.pixhist_y = xy[1], l.pixhist_frames = std::min(std::max(frames, 1), 6);
    } else if ((v = value("layerguides"))) l.layer_guides = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("volume"))) l.volume = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("volsteps"))) l.vol_steps = std::min(std::max(std::atoi(v), 1), 16);
    else if ((v = value("volgain"))) l.vol_gain = std::min(std::max(static_cast<float>(std::atof(v)), 0.0f), 100.0f);
    else if ((v = value("volhit"))) l.vol_hit = std::atoi(v) != 0;
    else if ((v = value("volcal"))) l.vol_cal = std::atoi(v) != 0;
    else if ((v = value("volstore"))) l.vol_store = std::atoi(v) != 0;
    else if ((v = value("volcell"))) l.vol_cell = std::min(std::max(static_cast<float>(std::atof(v)), 0.05f), 8.0f);
    else if ((v = value("terrainalb"))) l.terrain_alb = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("lateprobe"))) l.late_probe = std::min(std::max(std::atoi(v), 0), 1000);
    else if ((v = value("emission"))) l.emission = std::atoi(v) != 0;
    else if ((v = value("emismeasure"))) l.emis_measure = std::atoi(v) != 0;
    else if ((v = value("emistint"))) l.emis_tint = std::atoi(v) != 0;
    else if ((v = value("brightlog"))) l.bright_log = std::atoi(v) != 0;
    else if ((v = value("emitsample"))) l.emit_sample = std::atoi(v) != 0;
    else if ((v = value("panetwin"))) l.pane_twin = std::atoi(v) != 0;
    else if ((v = value("emitguide"))) l.emit_guide = std::atoi(v) != 0;
    else if ((v = value("emitcands"))) l.emit_cands = std::min(std::max(std::atoi(v), 1), 16);
    else if ((v = value("emitgain"))) l.emit_gain = std::min(std::max(static_cast<float>(std::atof(v)), 0.0f), 1000.0f);
    else if ((v = value("emitfull"))) l.emit_full = std::atoi(v) != 0;
    else if ((v = value("emitreuse"))) l.emit_reuse = std::min(std::max(std::atoi(v), 0), 255);
    else if ((v = value("emitanim"))) l.emit_anim = std::atoi(v) != 0;
    else if ((v = value("histfetch"))) l.hist_bilinear = std::strcmp(v, "nearest") != 0;
    else if ((v = value("emitacc"))) l.emit_acc = std::min(std::max(std::atoi(v), 1), 256);
    else if ((v = value("emithl"))) l.emit_hl = std::min(std::max(std::atoi(v), 1), 64);
    else if ((v = value("emitcut"))) l.emit_cut = std::max(static_cast<float>(std::atof(v)), 0.0f);
    else if ((v = value("reflskip"))) l.refl_skip = std::atoi(v) != 0;
    else if ((v = value("emisclamp"))) l.emis_clamp = num(v, 0.1f, 100000.0f, l.emis_clamp);
    else if ((v = value("emisgain"))) l.emis_gain = num(v, 0.0f, 1000.0f, l.emis_gain);
    else if ((v = value("emispattern"))) l.emis_pattern = num(v, 0.0f, 100.0f, l.emis_pattern);
    else if ((v = value("lightcut"))) l.light_cut = num(v, 0.0f, 0.25f, l.light_cut);
    else if ((v = value("lightfloor"))) l.light_floor = num(v, 0.0f, 0.1f, l.light_floor);
    else if ((v = value("ptscale"))) l.ptscale = std::atoi(v) == 1 || std::atoi(v) == 2 || std::atoi(v) == 4 ? std::atoi(v) : l.ptscale;
    else if ((v = value("ptjitter"))) l.ptjitter = std::atoi(v) != 0;
    else if ((v = value("sunacc"))) l.sunacc = std::min(std::max(std::atoi(v), 0), 1024);
    else if ((v = value("suncards"))) l.sun_cards = !std::strcmp(v, "cascade") ? 1 : !std::strcmp(v, "visible") ? 2 : !std::strcmp(v, "offscreen") ? 3 : !std::strcmp(v, "both") ? 0 : l.sun_cards;
    else if ((v = value("sunalpha"))) l.sun_alpha = !std::strcmp(v, "bits") ? 1 : !std::strcmp(v, "exact") ? 0 : l.sun_alpha;
    else if ((v = value("bouncealpha"))) alpha_from(v, l.bounce_alpha);
    else if ((v = value("specalpha"))) alpha_from(v, l.spec_alpha);
    else if ((v = value("flatfrom"))) l.flat_from = std::min(std::max(std::atoi(v), 0), 8);
    else if ((v = value("depth"))) l.depth = std::min(std::max(std::atoi(v), 1), 8);
    else if ((v = value("rrmin"))) l.rr_min = num(v, 0.02f, 1.0f, l.rr_min);
    else if ((v = value("spec"))) l.spec = std::atoi(v) != 0;
    else if ((v = value("specrough"))) l.spec_rough = num(v, 0.0f, 1.0f, l.spec_rough);
    else if ((v = value("movers"))) l.movers = std::atoi(v) != 0;
    else if ((v = value("movekeep"))) l.move_keep = std::min(std::max(std::atoi(v), 1), 1024);
    else if ((v = value("moveluma"))) l.move_luma = num(v, 0.01f, 100.0f, l.move_luma);
    else if ((v = value("motiondist"))) l.motion_dist = num(v, 0.0001f, 1.0f, l.motion_dist);
    else if ((v = value("movedist"))) l.move_dist = num(v, 0.0001f, 1.0f, l.move_dist);
    else if ((v = value("cap"))) l.cap = std::min(std::max(std::atoi(v), 1), 65535);
    else if ((v = value("settle"))) l.settle = std::min(std::max(std::atoi(v), 0), 600);
    else if ((v = value("log"))) l.log_frames = std::min(std::max(std::atoi(v), 0), 100000);
    else return false;
    return true;
}
/// The environment: RX_VK_RT_PT (the mode), and RX_VK_RT_PT_VIEW, _SUN, _SKY, _FACTOR, _CALPCT, _SKYLEVEL, _CONE, _CAP, _SETTLE, _LOG
inline Live live_from_env() {
    Live l;
    l.mode = mode_from(std::getenv("RX_VK_RT_PT"));
    const struct { const char* env; const char* word; } map[] = {{"RX_VK_RT_PT_VIEW", "view"},       {"RX_VK_RT_PT_SUNGAIN", "sungain"},   {"RX_VK_RT_PT_SKY", "sky"},   {"RX_VK_RT_PT_FACTOR", "factor"},
                                                                  {"RX_VK_RT_PT_CALPCT", "calpct"},   {"RX_VK_RT_PT_SKYLEVEL", "skylevel"}, {"RX_VK_RT_PT_CONE", "cone"}, {"RX_VK_RT_PT_CAP", "cap"},
                                                                  {"RX_VK_RT_PT_SETTLE", "settle"},   {"RX_VK_RT_PT_LOG", "log"},       {"RX_VK_RT_PT_SKYCOLOR", "skycolor"},
                                                                  {"RX_VK_RT_PT_LIGHTS", "lights"},   {"RX_VK_RT_PT_CANDS", "cands"}, {"RX_VK_RT_PT_LIGHTGAIN", "lightgain"}, {"RX_VK_RT_PT_BOUNCE", "bounce"},
                                                                  {"RX_VK_RT_PT_BOUNCEGAIN", "bouncegain"}, {"RX_VK_RT_PT_BOUNCEAMB", "bounceamb"}, {"RX_VK_RT_PT_HIT", "hit"},
                                                                  {"RX_VK_RT_PT_DEPTH", "depth"}, {"RX_VK_RT_PT_SUNALPHA", "sunalpha"}, {"RX_VK_RT_PT_SUNCARDS", "suncards"}, {"RX_VK_RT_PT_BOUNCEALPHA", "bouncealpha"}, {"RX_VK_RT_PT_PTSCALE", "ptscale"}, {"RX_VK_RT_PT_LATEKEEP", "latekeep"}, {"RX_VK_RT_PT_LATESURFACE", "latesurface"}, {"RX_VK_RT_PT_LATEGUIDE", "lateguide"}, {"RX_VK_RT_PT_WATERLIGHT", "waterlight"}, {"RX_VK_RT_PT_MATOCC", "matocc"}, {"RX_VK_RT_PT_LATECOPY", "latecopy"}, {"RX_VK_RT_PT_PROBEPIXEL", "probepixel"}, {"RX_VK_RT_PT_EMISSION", "emission"}, {"RX_VK_RT_PT_REFLSKIP", "reflskip"}, {"RX_VK_RT_PT_EMITSAMPLE", "emitsample"}, {"RX_VK_RT_PT_EMISTINT", "emistint"}, {"RX_VK_RT_PT_BRIGHTLOG", "brightlog"}, {"RX_VK_RT_PT_EMITCANDS", "emitcands"}, {"RX_VK_RT_PT_EMITCUT", "emitcut"}, {"RX_VK_RT_PT_EMITGAIN", "emitgain"}, {"RX_VK_RT_PT_EMITFULL", "emitfull"}, {"RX_VK_RT_PT_EMITACC", "emitacc"}, {"RX_VK_RT_PT_EMITREUSE", "emitreuse"}, {"RX_VK_RT_PT_HISTFETCH", "histfetch"}, {"RX_VK_RT_PT_EMITANIM", "emitanim"}, {"RX_VK_RT_PT_EMITHL", "emithl"}, {"RX_VK_RT_PT_EMISMEASURE", "emismeasure"}, {"RX_VK_RT_PT_EMISCLAMP", "emisclamp"}, {"RX_VK_RT_PT_EMISGAIN", "emisgain"}, {"RX_VK_RT_PT_EMISPATTERN", "emispattern"}, {"RX_VK_RT_PT_LIGHTCUT", "lightcut"}, {"RX_VK_RT_PT_LIGHTFLOOR", "lightfloor"}, {"RX_VK_RT_PT_PTJITTER", "ptjitter"}, {"RX_VK_RT_PT_SUNACC", "sunacc"}, {"RX_VK_RT_PT_SPECALPHA", "specalpha"}, {"RX_VK_RT_PT_FLATFROM", "flatfrom"}, {"RX_VK_RT_PT_RRMIN", "rrmin"}, {"RX_VK_RT_PT_SPEC", "spec"}, {"RX_VK_RT_PT_SPECROUGH", "specrough"},
                                                                  {"RX_VK_RT_PT_MOVERS", "movers"}, {"RX_VK_RT_PT_MOVEKEEP", "movekeep"}, {"RX_VK_RT_PT_MOVELUMA", "moveluma"}, {"RX_VK_RT_PT_MOVEDIST", "movedist"}, {"RX_VK_RT_PT_MOTIONDIST", "motiondist"}};
    for (const auto& m : map) {
        const char* e = std::getenv(m.env);
        if (!e || !*e) continue;
        char word[96];
        std::snprintf(word, sizeof word, "%s=%s", m.word, e);
        live_word(l, word);
    }
    return l;
}

// ---- the calibration's histogram ---------------------------------------------------------------------------------------------------------------------------------------------------------
/// For each pixel with a full guide, lit by the sun (N.L > kLitMin, not shadowed): the ratio of the game's lit colour's luminance to the luminance of albedo * sun colour * N.L / pi (the sun
/// term of the game's own lit shader, in the light block's units): a histogram of log2(ratio), kBins bins of kStep from kLo, one histogram for each class of guide
constexpr int kBins = 96, kClasses = 4;
constexpr float kLo = -16.0f, kStep = 0.25f, kLitMin = 0.3f;
inline int bin_of(float ratio) { return std::min(std::max(static_cast<int>(std::floor((std::log2(ratio) - kLo) / kStep)), 0), kBins - 1); }
inline float ratio_of_bin(int bin) { return std::exp2(kLo + (static_cast<float>(bin) + 0.5f) * kStep); }
/// The ratio at the quantile q of a histogram (0 when it is empty)
inline float quantile(const uint32_t* hist, float q, uint64_t* total_out = nullptr) {
    uint64_t total = 0;
    for (int i = 0; i < kBins; i++) total += hist[i];
    if (total_out) *total_out = total;
    if (!total) return 0.0f;
    const double want = std::min(std::max(static_cast<double>(q), 0.0), 1.0) * static_cast<double>(total);
    uint64_t sum = 0;
    for (int i = 0; i < kBins; i++) {
        sum += hist[i];
        if (static_cast<double>(sum) >= want && hist[i]) return ratio_of_bin(i);
    }
    return ratio_of_bin(kBins - 1);
}
/// The class a guide's flags fall in for the histograms: 0 F0 the constant and the channel order proven, 1 the order a guess, 2 a material's F0 read, 3 a material's F0 not found (-1: not a full guide)
inline int class_of_flags(uint32_t flags) {
    switch (rt_guide::cover_of(flags, false)) {
    case rt_guide::kCoverFull: return 0;
    case rt_guide::kCoverFullGuess: return 1;
    case rt_guide::kCoverFullMaterial: return 2;
    case rt_guide::kCoverFullApprox: return 3;
    default: return -1;
    }
}
/// The factor the pass keeps: the new one taken in by an exponential average (in the logarithm), where there are at least kMinPixels sunlit pixels; else the old one
constexpr uint32_t kMinPixels = 2000;
constexpr float kAverage = 0.9f;
inline float smoothed(float old_factor, float measured, uint64_t pixels) {
    if (pixels < kMinPixels || !(measured > 0.0f)) return old_factor;
    if (!(old_factor > 0.0f)) return measured;
    return std::exp2(kAverage * std::log2(old_factor) + (1.0f - kAverage) * std::log2(measured));
}

// ---- the camera, and what resets the accumulation -------------------------------------------------------------------------------------------------------------------------------------
/// The camera as the mode keeps it (without the jitter: the view matrix, the eye, the projection's two scales)
struct Camera {
    float view[16]{}, eye[3]{}, scale[2]{};
    float sun[3]{}, sun_colour[3]{};
    uint32_t width = 0, height = 0;
    uint32_t lights = 0;   // (a signature of the lights: the game's lamps, the grid's lights)
};
enum class Reset : uint8_t { kNone, kFirst, kCamera, kSun, kSize, kAsked, kLights };
inline const char* reset_name(Reset r) {
    static const char* const t[] = {"none", "first frame", "camera moved", "sun changed", "size changed", "asked", "lights changed"};
    return t[static_cast<int>(r)];
}
inline bool same(float a, float b, float tol) { return std::fabs(a - b) <= tol * (1.0f + std::fabs(a) + std::fabs(b)); }
// ---- the light that moves: a slow change of the sun or of the lights shortens the history, a jump restarts it ----------------------------------------------------------------------------------
// The game's clock moves the sun all the time (its colour changes in the fourth digit a minute), so a change is the rule, not a reason to start again. What a change does instead: the accumulation's memory is held to
// the number of frames over which the light moves by an amount the picture can take (kSunTol of angle, kColourTol of colour), judged by the change a frame, smoothed. A jump (a time skip: the direction by more than
// kSunJump, a colour component by more than kColourJump of itself) or an area change (the lights' counts) restarts; a small change of the lights' counts cuts the history to kLightsKeep frames once.
inline constexpr float kSunJump = 0.0524f;     // (3 degrees)
inline constexpr float kColourJump = 0.34f;    // (a component more than a third of itself away: a factor of 1.5)
inline constexpr float kSunTol = 0.0017f;      // (0.1 degree: a shadow's edge a metre from its caster moves by under 2 millimetres)
inline constexpr float kColourTol = 0.01f;     // (a hundredth of the colour)
inline constexpr uint32_t kDriftFloor = 16;    // (the memory is never held below this)
inline constexpr uint32_t kLightsKeep = 32;    // (the history a small change of the lights leaves: it blends in over about a second)
inline float sun_angle(const float a[3], const float b[3]) {
    const float la = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], lb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
    if (la < 1e-6f || lb < 1e-6f) return la < 1e-6f && lb < 1e-6f ? 0.0f : 3.14159265f;   // (no direction known: the same as no direction, another than a known one)
    const float cx = a[1] * b[2] - a[2] * b[1], cy = a[2] * b[0] - a[0] * b[2], cz = a[0] * b[1] - a[1] * b[0];   // (atan2 of the cross and the dot: exact for the tiny angles a slow sun makes, where acos's argument is 1)
    return std::atan2(std::sqrt(cx * cx + cy * cy + cz * cz), a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
}
inline float colour_change(const float a[3], const float b[3]) {
    float worst = 0.0f;
    for (int i = 0; i < 3; i++) worst = std::max(worst, std::fabs(b[i] - a[i]) / std::max(std::max(std::fabs(a[i]), std::fabs(b[i])), 1e-3f));
    return worst;
}
enum class LightsChange : uint8_t { kSame, kSmall, kBig };
/// The lights' signature (Camera::lights: bit 0 lights on, the game's lamps from bit 1, the grid's lights from bit 12, bit 31 the bounce) between two frames: a switch or a list that appears or goes is big; a count that
/// moves by at most a quarter (and at least two) is small
inline LightsChange lights_change(uint32_t was, uint32_t now) {
    if (was == now) return LightsChange::kSame;
    if (((was ^ now) & (1u | (1u << 31))) != 0) return LightsChange::kBig;
    const uint32_t wl = (was >> 1) & 0x7ffu, nl = (now >> 1) & 0x7ffu, wg = (was >> 12) & 0x7ffffu, ng = (now >> 12) & 0x7ffffu;
    const uint32_t was_n = wl + wg, now_n = nl + ng;
    if (was_n == 0 || now_n == 0) return LightsChange::kBig;
    const uint32_t moved = (wl > nl ? wl - nl : nl - wl) + (wg > ng ? wg - ng : ng - wg);
    return moved <= std::max(2u, was_n / 4) ? LightsChange::kSmall : LightsChange::kBig;
}
/// The light's change a frame, smoothed (an exponential mean over about ten frames)
struct Drift {
    float angle = 0.0f, colour = 0.0f;   // (radians, share of the colour a frame)
};
/// Whether the camera moved between two frames (the view, the eye, the projection's scales, as reset_between tells it)
inline bool camera_moved(const Camera& was, const Camera& now) {
    for (int i = 0; i < 16; i++)
        if (!same(was.view[i], now.view[i], 1e-5f)) return true;
    for (int i = 0; i < 3; i++)
        if (!same(was.eye[i], now.eye[i], 1e-5f)) return true;
    for (int i = 0; i < 2; i++)
        if (!same(was.scale[i], now.scale[i], 1e-5f)) return true;
    return false;
}
/// Why the accumulation restarts between two frames (kNone: it goes on). The jitter is not in the view matrix, so a camera that stands is the same to within a float's rounding
/// (camera_counts false: a camera that moved is no reason, the history is carried through the motion: D1)
inline Reset reset_between(const Camera& was, const Camera& now, bool asked, bool camera_counts = true) {
    if (asked) return Reset::kAsked;
    if (was.width != now.width || was.height != now.height) return Reset::kSize;
    if (camera_counts && camera_moved(was, now)) return Reset::kCamera;
    if (sun_angle(was.sun, now.sun) > kSunJump || colour_change(was.sun_colour, now.sun_colour) > kColourJump) return Reset::kSun;   // (a jump: a slow drift is drift_update's)
    if (lights_change(was.lights, now.lights) == LightsChange::kBig) return Reset::kLights;
    return Reset::kNone;
}
/// The drift's update with this frame's light against the frame before's
inline void drift_update(Drift& d, const Camera& was, const Camera& now) {
    d.angle += 0.1f * (sun_angle(was.sun, now.sun) - d.angle);
    d.colour += 0.1f * (colour_change(was.sun_colour, now.sun_colour) - d.colour);
}
/// The most frames the accumulation may remember while the light drifts at this rate: the frames in which it moves kSunTol (or its colour kColourTol), at least kDriftFloor and at most `cap`
inline uint32_t drift_cap(const Drift& d, uint32_t cap) {
    const float frames = std::min(kSunTol / std::max(d.angle, 1e-9f), kColourTol / std::max(d.colour, 1e-9f));
    return std::min(cap, std::max(kDriftFloor, static_cast<uint32_t>(std::min(frames, 1e9f))));
}
/// The picture shows once the camera has stood `settle` frames (the frames since a reset, counting from 0)
inline bool shows(uint32_t frames_since_reset, int settle) { return static_cast<int>(frames_since_reset) >= settle; }
/// The accumulation's step for the frame that is the n-th (n counts from 1) with the memory held at cap: mean += (x - mean) * step
inline float step_of(uint32_t n, uint32_t cap) { return 1.0f / static_cast<float>(std::min(std::max(n, 1u), std::max(cap, 1u))); }

// ---- the counters' words (a slot a frame, read five frames later) ------------------------------------------------------------------------------------------------------------------------
constexpr uint32_t kSlots = 8, kReadBehind = 5;
enum : uint32_t {
    kCntPixels = 0,   // (all the pixels of the pass)
    kCntSky,          // (depth 1)
    kCntNone,         // (a lit pixel with no guide)
    kCntShading,      // (normal and roughness only)
    kCntFull,         // (every guide: the four classes below add up to it)
    kCntClass0, kCntClass1, kCntClass2, kCntClass3,   // (full, by class_of_flags)
    kCntLit,          // (full guide, sunlit, unshadowed, N.L over kLitMin: the calibration's pixels)
    kCntShadowed,     // (full guide, N.L over kLitMin, the sun's ray blocked)
    kCntWritten,      // (pixels the picture was written to)
    kCntPaths,        // (rays traced: the sun's, the sky's and the lights' of the surface, the further bounces' and the specular rays; the bounce hits' sun and light rays are counted apart)
    kCntSkyHit,       // (the sky ray met something: the sky is not seen there)
    kCntFar3, kCntFar4,   // (depth over 0.999, over 0.9999: far pixels, where the sky's own pixels may be, though their depth is not 1)
    kCntLightRays = 20,   // (P2: the reservoir's shadow rays)
    kCntLightPicks,       // (pixels that had a light kept)
    kCntLightNone,        // (pixels with candidates and none that reaches them)
    kCntEmissive,         // (pixels on an emitter's own surface: the game's colour stays)
    kCntBounceHit,        // (P3: bounce rays that met a surface and were shaded)
    kCntBounceSun,        // (their sun rays)
    kCntBounceLight,      // (their reservoir rays)
    kCntGameLuma = 27, kCntGameN = 28,   // (the game's own lit colour's luminance summed over the covered pixels, x 8, and their number: the game's colour must not change with the mode)
    kCntHitRecord = 29, kCntHitTexture = 30, kCntHitMean = 31,   // (hits by where the colour came from: a residual, a texture, the instance's mean albedo)
    kCntFogBefore = 16, kCntFogBeforeN = 17, kCntFogAfter = 18, kCntFogAfterN = 19,   // (the scene's colour's luminance over the opaque world, before and after the fog's composite, x 8, and the pixels)
    kHistAt = 32,     // (kClasses x kBins words)
    kAmbHistAt = kHistAt + kClasses * kBins,   // (kBins words: on pixels the sun does not light, log2 of the game's lit luminance over the guide's albedo luminance: the irradiance over pi the game's ambient implies, in the picture's units)
    kCubeHistAt = kAmbHistAt + kBins,          // (kBins words: on the same pixels, log2 of the cube's luminance along the normal at the blurriest level, decoded: what the sky gives a lit program's diffuse lookup)
    kCntMoved = kCubeHistAt + kBins,           // (the per-pixel reset: pixels whose distance, normal or albedo changed against the accumulated ones: restarted)
    kCntNear,                                  // (pixels next to one that restarted a frame before: their history cut short)
    kCntLumaShort,                             // (pixels whose game colour's luminance changed: their history cut short)
    kCntBounceMore,                            // (P4: rays of the second bounce on that met a surface)
    kCntRouletteKilled,                        // (paths a Russian roulette ended)
    kCntRouletteKept,                          // (paths it let go on: each of them a ray)
    kCntSpecRays,                              // (the specular rays, on the smooth surfaces)
    kCntSpecMet,                               // (of them, those that met a surface: the rest met the sky)
    kCntDiffDist,                              // (P5: the diffuse sky ray's hit distances summed, in centimetres; their number is kCntSkyHit)
    kCntSpecDist,                              // (the specular rays' hit distances summed, in centimetres; their number is kCntSpecMet)
    kCntMotionOn,                              // (D0: covered pixels whose place in the frame before is on the screen)
    kCntMotionOk,                              // (of them, those whose surface there is the same: distance, normal and albedo within the tolerances)
    kCntMotionMoved,                           // (of them, those that moved by more than half a texel)
    kCntMotionShift,                           // (the moved ones' shift, in 1/16 texels, summed)
    kCntPdCovered,                             // (D1: pixels the denoiser had, the covered ones)
    kCntPdReused,                              // (of them, those whose diffuse history was carried over: some tap kept)
    kCntPdSpecVirtual,                         // (specular histories found at the reflection's virtual place)
    kCntPdSpecSurface,                         // (specular histories found at the surface's own place)
    kCntPdClamped,                             // (samples cut for being far above the history's mean)
    kCntPdDiffLength,                          // (the diffuse histories' lengths summed after this frame's sample)
    kCntPdSpecLength,                          // (the specular histories')
    kCntPdSpecNone,                            // (specular histories that found nothing)
    kCntLightFloored = 630,                    // (the lights' floor: pixels whose lights weighed under lightfloor of their own colour: they took none and traced none)
    kCntLightGave,                             // (pixels whose light gave at least lightfloor (a hundredth with no floor) of the pixel's own colour: what "a light kept" does not say)
    kCntLightCut,                              // (kept lights under lightcut that were not traced, by chance)
    kCntLightPane,                             // (shadow rays that went to a point of a real pane: panes=point)
    kCntProbe,                                 // (the pixel probe's six words: 1 | flags << 8 | roughness x 255 << 16 | covered << 24; the game's colour as three floats; the albedo and F0 as RGBA8)
    kCntProbeEnd = kCntProbe + 5,
    kCntLateSeen = 640,                        // (latecopy: covered pixels the late layers' pass looked at)
    kCntLateRatio,                             // (pixels where a late draw darkened or recoloured a channel: the mode's colour is scaled by final over before)
    kCntLateAdd,                               // (pixels where a late draw added light in a channel: the mode's colour has the difference added)
    kCntLateChanged,                           // (pixels the rule changed)
    kCntAlphaCand = 644,                       // (the sun's rays: cut-out candidates met)
    kCntAlphaNoBits,                           // (of them, confirmed solid for want of bits: no table entry, a level or a triangle out of range, past the cap of 64, no word)
    kCntAlphaNoExact,                          // (the bits decided: no exact row (sunalpha=exact, a cell the bits cover))
    kCntAlphaNoTex,                            // (an exact row with no texture the table could lend, or of a kind that has none: the bits decided)
    kCntEmitHits = 648,                        // (the materials' emission: hits that carried one)
    kCntEmitSum,                               // (their luminance, after the clamp, summed x 16)
    kCntEmitMax,                               // (the largest one, before the clamp, x 16)
    kCntEmitPixels,                            // (covered pixels that showed their own surface's emission)
    kCntEmitCmpN = 652,                        // (slots of #727's glow family measured this frame: compared with their record)
    kCntEmitRec,                               // (their records' luminance summed x 16)
    kCntEmitMeas,                              // (their measured luminance summed x 16)
    kCntProbeEye = 655,                        // (the probe's eye ray: 1 | hit << 1 | material slot << 8; the instance's number in the top level; the distance as a float)
    kCntEyeNone = 658,                         // (covered pixels whose eye ray met no instance)
    kCntEyeZero,                               // (... met an instance whose slot has no emission record (alpha 0))
    kCntEyeGlow,                               // (... a record of the glow family (alpha 1 or 2))
    kCntEyeWin,                                // (... a window class's record (alpha 3))
    kCntEyeBright,                             // (covered pixels the game shows bright (luminance over 0.15) whose slot has no record or that met no instance: what the mode shows dark)
    kCntHitGlow,                               // (path hits on a slot of the glow family)
    kCntHitWin,                                // (path hits on a slot of alpha 3)
    kCntHitWinZero,                            // (... of them, whose measured mean was nothing: the slot was not on the screen lately)
    kCntWinFlagged = 666,                      // (slots whose record says alpha 3 now)
    kCntWinMeasured,                           // (... measured this frame (a covered pixel of it was on the screen))
    kCntWinHeld,                               // (... holding a mean (weight above 0))
    kCntWinMean,                               // (their means' luminance x weight, summed x 1024, each held to 8)
    kCntProbeRec = 670,                        // (the probe pixel's slot record: red, green, blue, alpha as floats, and the measured mean's luminance)
    kCntProbeSun = 675,                        // (the probe's sun ray from its surface point: two lists, with the shadow rays' mask and without bit 0x80, of 13 words: 1 << 8 | hits, then up to six (instance, distance as a float))
    kCntProbeSunWords = 13,
    kCntEmitSampleReceivers = 701,             // (emitsample: receivers that asked: a primary surface or a bounce hit whose cell has lights)
    kCntEmitSampleCands,                       // (candidates drawn that had triangles)
    kCntEmitSampleNone,                        // (receivers none of whose candidates gave a target)
    kCntEmitSampleRays,                        // (shadow rays traced)
    kCntEmitSampleLit,                         // (... that reached the point)
    kCntEmitSampleMany,                        // (receivers whose cell holds more lights than the reservoir looked at)
    kCntEmitSampleSum,                         // (the luminance added, summed x 1024, each receiver's held to 4)
    kCntEmitSampleGuess,                       // (... of it from a guess (a pane with no record: the folded colour))
    kCntEmitSampleFallback,                    // (... of it from a window with no measured mean (the folded colour of the list))
    kCntEmitSamplePrimary,                     // (... at primary surfaces)
    kCntEmitSampleBounce,                      // (... at bounce hits)
    kCntKeptOnEmitter = 712,                   // (covered pixels with no record whose game colour was kept: on the own surface of a light of ours (a lantern's glass, a pane))
    kCntOffRays = 713,                         // (suncards=offscreen: second rays of the shadow-only classes traced (a ray that reached the sky pays one for each card it steps over))
    kCntOffCounted,                            // (... whose hit lay outside what the camera shows: the ray is blocked)
    kCntOffIgnored,                            // (... whose hit lay inside: the camera's own card is the first ray's, the cascade's copy is stepped over)
    kCntShadowKind = 716,                      // (12 words: emissive shadow rays traced by the kind of light (bulb, pane, glass, window), 716..719; reached the point 720..723; candidates with no triangles 724, with no emission 725, with no target while they radiate (the receiver's side, the cut) 726; 727 unused)
    kCntPaneOpen = 727,                        // (ours: panes whose near side is closed in, the low 24 bits; undecided (the room's record) in the top 8)
    kCntProbeEye2 = 728,                       // (the probe's eye ray with the shadow-only classes 0x88: 3 | slot << 8, the instance, the distance)
    kCntEmitSampleEnd = kCntProbeEye2 + 2,
    kCntSunReused = 731,                       // (the sun's history: covered pixels that took history)
    kCntSunFresh,                              // (... started afresh: no history (a new surface, the first frame))
    kCntSunSkinned,                            // (... in a skinned caster's shadow: no history kept)
    kCntSunEnd = kCntSunSkinned + 1,           // (734 free)
    kCntPaneRoom = 734,                        // (ours: panes whose near side is outdoors)
    kCntEmitFull = 735,                        // (the full-size emitter term, 8 words: pixels asked, none kept, shadow rays, reached, diffuse light x 1024, highlight light x 1024, pixels shadowed by a skinned caster only, pixels that took diffuse history)
    kCntEmitFullEnd = kCntEmitFull + 7,
    kCntLateSurface = 743,                     // (the late layers: covered pixels a surface layer painted, taken by the ratio rule)
    kCntEmitSrc = 744,                         // (8 words: the sampler's light by what the kept light radiates by x 1024: a texture's mean, an estimate, a bulb, a flame; then kept points on an emitter's back face refused before the ray, on the receiver's far side)
    kCntEmitSrcEnd = kCntEmitSrc + 7,
    kCntEmitHist = 752,                        // (8 words: the full-size emitter term's histories: pixels, the diffuse history's lengths summed, those at the cap, the highlight's lengths summed, at its cap, pixels whose kept light of the frame before was a candidate, that chose it again, that boosted it as lit)
    kCntEmitHistEnd = kCntEmitHist + 7,
    kCntLateReguided = 760,                    // (the late layers: covered pixels a guided draw painted after the copy (their albedo guide differs): left to the mode)
    kCntLateWriting = 761,                     // (the late layers: covered pixels a depth-writing alpha layer painted, taken by the ratio rule under latesurface=2)
    kCntEmitAnim = 762,                        // (4 words: the emitters' history scaled by the change of the lights' emission: pixels rescaled, the sum of the luminance ratios x 1024, pixels cut short because a light or the pixel moved, pixels that had the record to compare)
    kCntEmitAnimEnd = kCntEmitAnim + 3,
    kCntOcc = 766,                             // (2 words: matocc: covered primary surfaces that took the game's occlusion, the sum of its red x 1024)
    kCntOccEnd = kCntOcc + 1,
    kCntVolume = 768,                          // (ours: the fog volume's marches, 8 words: rays that marched, steps in cells the frustum gave this frame, steps in cells of the store from earlier frames, steps outside the store, the light gathered x 1024 from each of the first two, shadow rays attenuated, the sum of their transmittance's luminance x 1024)
    kCntVolFill = 776,                         // (4 words, the fill pass's: cells the frustum updated this frame, cells kept from earlier frames, cells that changed hands (the window moved, or cleared), of those the ones left empty)
    kCntPaneTwin = 780,                        // (4 words, ours: the pane's shadow rays that reached it by crossing its own surface or twins of it (the depth pre-pass model of the glass, its lattice, its frame; the old end 30 cm out stopped these), those stopped by something else (a real blocker); the sun's rays from a pane's far face, the same two)
    kCntPaneTwinEnd = kCntPaneTwin + 3,
    kCntEmitGuide = 784,                       // (2 words, ours: the emission guide: covered pixels that took the guide's emission as their own, and the sum of its luminance x 1024)
    kCntEmitGuideEnd = kCntEmitGuide + 1,
    kCntGuideBound = 786,                      // (ours: the emission guide's covered pixels held to the hard bound)
    kCntSunPassed = 787,                       // (ours, sunpass: the sun's rays that crossed an opening's instance, from a sample of one pixel in sixteen, x 16)
    kCntSunDropped = 788,                      // (ours, sunpass: the pane samples whose far-face term dropped the sun's part)
    kCntVolCheck = 789,                        // (ours, 8 words, rt_volume_check.comp: the calibration against the composite on 4096 pixels a frame: pixels counted, the composite's in-scatter summed x 4096, the live march's and a 32 steps march's through the store, the dense one's per-pixel ratio x 1024 and its square x 256, the composite's transmittance x 1024 and the dense march's)
    kCntVolCheckEnd = kCntVolCheck + 7,
    kCntWords = kCntVolCheckEnd + 1,
};
static_assert(kCntMoved == 608 && kCntPdCovered == 622 && kCntLightFloored == 630 && kCntProbe == 634 && kCntLateSeen == 640 && kCntAlphaCand == 644 && kCntEmitHits == 648 && kCntEmitCmpN == 652 && kCntProbeEye == 655 && kCntEyeNone == 658 && kCntWinFlagged == 666 && kCntProbeRec == 670 && kCntProbeSun == 675 && kCntEmitSampleReceivers == 701 && kCntKeptOnEmitter == 712 && kCntOffRays == 713 && kCntShadowKind == 716 && kCntProbeEye2 == 728 && kCntSunReused == 731 && kCntEmitFull == 735 && kCntLateSurface == 743 && kCntEmitSrc == 744 && kCntEmitHist == 752 && kCntLateReguided == 760 && kCntLateWriting == 761 && kCntEmitAnim == 762 && kCntOcc == 766 && kCntVolume == 768 && kCntVolFill == 776 && kCntPaneTwin == 780 && kCntEmitGuide == 784 && kCntGuideBound == 786 && kCntSunPassed == 787 && kCntSunDropped == 788 && kCntVolCheck == 789 && kCntWords == 797 && kCntWords <= 832, "the counters' words");
/// The luminance sums are fixed point: the group's sum times kLumaScale, a pixel's luminance held at kLumaMax
constexpr float kLumaScale = 8.0f, kLumaMax = 16.0f;

struct Counts {
    uint32_t w[kCntWords]{};
};
/// The log's text for the quantiles of a histogram: p10 p25 p50 p75 p90 and the pixels
inline std::string quantiles_text(const uint32_t* hist) {
    uint64_t n = 0;
    const float p50 = quantile(hist, 0.5f, &n);
    char buf[160];
    std::snprintf(buf, sizeof buf, "%llu px: %.3g / %.3g / %.3g / %.3g / %.3g", static_cast<unsigned long long>(n), static_cast<double>(quantile(hist, 0.1f)), static_cast<double>(quantile(hist, 0.25f)),
                  static_cast<double>(p50), static_cast<double>(quantile(hist, 0.75f)), static_cast<double>(quantile(hist, 0.9f)));
    return buf;
}
/// All the classes' histograms added
inline void add_classes(const Counts& c, uint32_t* total) {
    for (int b = 0; b < kBins; b++) {
        uint32_t s = 0;
        for (int k = 0; k < kClasses; k++) s += c.w[kHistAt + k * kBins + b];
        total[b] = s;
    }
}

struct Snapshot {
    uint64_t frame = 0, frames_run = 0;
    Mode mode = Mode::kSun;
    uint32_t width = 0, height = 0;
    float factor_used = 0.0f;   // (the factor the pass used: the measured one, or the knob's)
    bool factor_knob = false;
    uint32_t accumulated = 0, cap = 0;   // (the frames of the accumulation now)
    uint32_t resets[7]{};                // (by Reset)
    uint32_t held = 0;                   // (frames the picture was held back: the camera moved, or was not settled)
    bool cube = false;
    const char* cube_why = "";
    float sun_colour[3]{}, decode[2]{}, ambient[3]{}, ground[3]{}, ambient_scale = 0.0f;
    bool sun_known = false;
    // P2, P3
    bool lights = false;                 // (the reservoir runs)
    int cands = 0;
    uint32_t game_lamps = 0, grid_lights = 0, di_aside = 0;   // (the game's lamps in the list, the grid's lights, the frames the lantern pass stood aside)
    bool grid = false, list = false;
    bool bounce = false, hit_pipe = false, movers = false, spec = false, camera_moved = false, denoise = false;
    int dn_passes = 0;
    std::string nrd;                     // (the denoiser plug-in's own line, vk_rt_nrd.cpp status_text: empty while it is not in use)
    float drift_angle = 0.0f, drift_colour = 0.0f;   // (the sun's change a frame, smoothed: radians, share of its colour)
    uint32_t imgs_made = 0, imgs_freed = 0, imgs_pending = 0;   // (the images of the mode: made and freed since the start, waiting to be freed)
    uint64_t bytes_live = 0, bytes_pending = 0;               // (their memory: held, and waiting to be freed)
    uint32_t bl_capacity = 0, bl_used = 0;                    // (the bindless table of the hit records: its slots and those in use)
    uint64_t bl_given = 0, bl_expired = 0, bl_full = 0, bl_refused = 0, bl_stale = 0;
    uint32_t memory_cap = 0, capped_frames = 0, light_cuts = 0, sun_drifts = 0;
    int depth = 1;
    bool sun_split = false;            // (denoise=2: the sun's direct light is at full size outside the denoiser)
    int scale_wanted = 1, scale = 1;   // (the indirect light's scale asked for, and the one in use: 1 when the plug-in is not the denoiser)
    uint32_t scaled_w = 0, scaled_h = 0;
    int sample_off[2]{};
    bool ptjitter = false;
    int sunacc = 0;
    AlphaMode bounce_alpha = AlphaMode::kBits, spec_alpha = AlphaMode::kBits;   // (the levers' values)
    int sun_alpha = 0;
    int sun_cards = 0;                              // (suncards: 0 both, 1 cascade, 2 visible, 3 offscreen)
    uint64_t cards_left = 0, cards_placed = 0, cards_left_max = 0, cards_placed_max = 0;   // (instances this frame's choice leaves out, of those placed; the most of either since the word changed: the frame all rows are placed again)
    bool emis_measure = false;                      // (emismeasure on)
    bool refl_skip = false;                         // (reflskip on)
    bool emit_sample = false;                       // (emitsample on and emission on: the emissive triangles are sampled)
    bool emit_guide = true, sun_pass = false;       // (ours: emitguide, and sunpass (the emitters' word): the status lines')
    bool emis_tint = false;
    bool emit_full = false;                         // (emitfull on)
    int emit_acc = 0, emit_hl = 0, emit_reuse = 0;
    bool hist_bilinear = true;
    bool emit_anim = false;
    bool mat_occ = false;
    float glow_strength = 1.0f;                     // (the glow strength in use: emitgain, or the menu row's)
    std::string bright_top;
    std::string slot_report;                        // (the slots on the screen: the stored record beside what the game shows there, host-made)                         // (the programs of the bright covered pixels with no record, host-made)
    bool eye2_hit = false;                          // (the probe's second eye ray, the shadow-only classes, met an instance)
    uint32_t eye2_instance = 0, eye2_slot = 0;
    float eye2_distance = 0.0f;
    int emit_cands = 0;
    uint64_t refl_skipped = 0;                      // (lit draws since the start whose reflection was skipped)
    std::string refl_rows;                          // (the reflections' rows and limits: vk_rt.h refl_rows_text)
    bool emission = false;                          // (emission on)
    float emis_clamp = 0.0f;
    bool sun_exact = false;   // (the sun's rays had the game's texture for the cut-outs' candidates this frame)
    int flat_from = 0;
    bool late_copy = false;                   // (latecopy on)
    uint32_t late_copies = 0, late_dirty = 0;   // (frames a copy was taken, frames that had a guided draw after it)
    bool late_keep = false;                   // (latekeep: the pixels blended lit draws touched keep the game's colour)
    int late_surface = 0;                     // (latesurface: 0 off, 1 decals, 2 and the depth-writing layers)
    uint32_t late_writing_pixels = 0;         // (covered pixels a depth-writing alpha layer painted: the ratio rule took them under latesurface=2)
    std::string unguided_report;              // (the opaque draws into the scene of programs the guide patch did not take, by program and draws: the pixels of their triangles are the game's own colour in the mode's picture)
    uint64_t layer_real = 0;                  // (the surface layers' draws that stored into the real guides since the start)
    std::string guide_sets;                   // (the guide image sets made since the start, by scene size)
    std::string water_report;                 // (the water programs: what the patch found, the draws with the variant and with the game's lighting, and why)
    std::string surface_programs;             // (the blended lit draws since the last status, by program and class)
    bool late_guide = false;                  // (lateguide on)
    uint32_t late_recopies = 0;               // (copies taken again after a guided draw, since the start)
    uint32_t late_surface_pixels = 0;         // (covered pixels a surface layer painted this frame: the ratio rule took them)
    float probe_x = -1.0f, probe_y = -1.0f;   // (the pixel probe's place, fractions; -1 off)
    bool eye_hit = false, eye_known = false;   // (the probe's eye ray met an instance; the scene knows what it was made from)
    uint32_t eye_instance = 0, eye_slot = 0, eye_mask = 0, eye_triangles = 0;
    uint64_t eye_program = 0, eye_geometry = 0;
    float eye_distance = 0.0f;
    char eye_kind = 0;
    std::string eye_sources, sun_lines;   // (the probe: what placed the eye's instance and which camera instances share its block or matrix (the casters' census); the sun ray from its surface point, in order, with the shadow rays' mask and without 0x80)
    float lights_cut_share = 0.0f, lights_floor_share = 0.0f;   // (lightcut, lightfloor)
    bool panes_point = false;                                   // (the lamp agent's panes=point is on)
    const char* hit_why = "";
};
inline double mean_luma(const Counts& c, uint32_t sum_at, uint32_t n_at) { return c.w[n_at] ? static_cast<double>(c.w[sum_at]) / kLumaScale / c.w[n_at] : 0.0; }
/// The levers that are not at their defaults, for the paths' line: empty when none is
inline std::string levers_text(const Snapshot& s) {
    char t[900];
    int n = 0;
    t[0] = 0;
    if (s.bounce_alpha != AlphaMode::kBits) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; cut-outs of the bounce's rays: %s", alpha_name(s.bounce_alpha));
    if (s.spec_alpha != AlphaMode::kBits) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; cut-outs of the specular ray's: %s", alpha_name(s.spec_alpha));
    if (s.sun_cards == 1) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the sun's rays meet the cascades' leaf cards only, not the camera's (suncards=cascade: the game's shadow map holds the cascades' alone)");
    else if (s.sun_cards == 2) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the mode's rays take no instance that exists only for the shadow map, neither the cascades' cards nor the remembered casters (suncards=visible: everything the camera does not show, now or never, casts and bounces nothing)");
    if (s.sun_cards == 3) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the mode's rays take the real models first (mask 0x17) and, only for a ray that reached the sky, the shadow-only classes (0x88) where their hit lies outside what the camera shows, a 5 %% band inside the screen's edge counting as outside (suncards=offscreen)");
    if (s.sun_cards != 0) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the choice leaves out %llu of the %llu instances placed this frame (%llu of %llu in the frame that placed the most since the word changed: all rows placed again)", static_cast<unsigned long long>(s.cards_left),
                                             static_cast<unsigned long long>(s.cards_placed), static_cast<unsigned long long>(s.cards_left_max), static_cast<unsigned long long>(s.cards_placed_max));
    if (s.sun_alpha == 1) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the sun's cut-outs by the baked bits alone (sunalpha=bits)");
    else if (s.sun_exact) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the sun's cut-outs by the game's texture where the exact rows are (sunalpha=exact)");
    else n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the sun's cut-outs by the baked bits (the exact test is not in use: no exact rows, no hit records or no pipeline)");
    if (s.flat_from > 0) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; hits flat (the instance's mean albedo) from bounce %d", s.flat_from);
    if (s.scale > 1)
        n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; indirect light at 1/%d a side (%ux%u, the sample pixel of a block %s (%d, %d)%s), the sun's direct light at full size%s", s.scale, s.scaled_w, s.scaled_h,
                           s.ptjitter ? "moving through it, now at" : "at", s.sample_off[0], s.sample_off[1], s.ptjitter ? ", the plug-in told the jitter" : "", s.sunacc > 1 ? " (kept per pixel across frames, through the motion vectors)" : "");
    else if (s.scale_wanted > 1)
        n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; indirect light at full size (1/%d asked for: it needs denoise=2 with the plug-in running)", s.scale_wanted);
    if (s.late_keep) n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; late layers: the pixels blended lit draws touched keep the game's colour (latekeep=1)");
    if (s.sun_split && s.scale == 1)
        n += std::snprintf(t + n, sizeof t - static_cast<size_t>(n), "; the sun's direct light at full size, outside the denoiser (denoise=2 at every scale)");
    return t;
}
/// The status as one text, its lines apart by newlines: the log cuts a line at about 1,030 characters, so each stays under kLineMost (the log's cut, with room). status_lines splits it
inline std::string status_line(const Snapshot& s, const Counts& c) {
    char buf[20000];
    const uint64_t pixels = c.w[kCntPixels];
    const auto pct = [&](uint32_t n) { return pixels ? 100.0 * static_cast<double>(n) / static_cast<double>(pixels) : 0.0; };
    uint32_t total[kBins];
    add_classes(c, total);
    const double fog_before = mean_luma(c, kCntFogBefore, kCntFogBeforeN), fog_after = mean_luma(c, kCntFogAfter, kCntFogAfterN);
    int at = std::snprintf(buf, sizeof buf,
                  "vk: rt path: %s, %ux%u, frame %llu (the pass has run %llu frames); pixels %llu: %.1f %% sky (depth 1; %.1f %% over 0.999, %.1f %% over 0.9999), %.1f %% lit with no guide, %.1f %% normal and roughness only, %.1f %% full guides "
                  "(%.1f %% F0 0.04 and the channel order proven, %.1f %% order a guess, %.1f %% a material's F0, %.1f %% a material's F0 not found); sun %s (colour %.4g %.4g %.4g), cube %s%s, decode s %.4g k %.4g, "
                  "the game's hemisphere sky %.3g %.3g %.3g ground %.3g %.3g %.3g ambient scale %.4g; "
                  "\nvk: rt path: calibration: %u sunlit unshadowed full-guide pixels (%u shadowed), ratio game/predicted p10 p25 p50 p75 p90 %s; all classes; class 0: %s, 1: %s, 2: %s, 3: %s; factor used %.4g (%s); "
                  "\nvk: rt path: the game's own lit colour: mean luminance %.5g over the covered pixels (it must not change with the mode); "
                  "the game's ambient where the sun does not light: its lit luminance over the albedo's, p10 .. p90 %s, the cube's diffuse luminance along the normal %s; "
                  "fog: the opaque world's mean luminance %.5g before the composite, %.5g after (ratio %.4f over %u / %u pixels); "
                  "\nvk: rt path: picture: %u pixels written, %u rays, %u sky rays met a surface, accumulated %u of at most %u frames, %u frames held back; resets: first %u, camera %u, sun %u, size %u, asked %u, lights %u",
                  mode_name(s.mode), s.width, s.height, static_cast<unsigned long long>(s.frame), static_cast<unsigned long long>(s.frames_run), static_cast<unsigned long long>(pixels), pct(c.w[kCntSky]),
                  pct(c.w[kCntFar3]), pct(c.w[kCntFar4]), pct(c.w[kCntNone]), pct(c.w[kCntShading]), pct(c.w[kCntFull]), pct(c.w[kCntClass0]), pct(c.w[kCntClass1]), pct(c.w[kCntClass2]), pct(c.w[kCntClass3]),
                  s.sun_known ? "read" : "NOT READ", static_cast<double>(s.sun_colour[0]), static_cast<double>(s.sun_colour[1]), static_cast<double>(s.sun_colour[2]), s.cube ? "found" : "not found",
                  s.cube ? "" : s.cube_why, static_cast<double>(s.decode[0]), static_cast<double>(s.decode[1]), static_cast<double>(s.ambient[0]), static_cast<double>(s.ambient[1]), static_cast<double>(s.ambient[2]),
                  static_cast<double>(s.ground[0]), static_cast<double>(s.ground[1]), static_cast<double>(s.ground[2]), static_cast<double>(s.ambient_scale), c.w[kCntLit], c.w[kCntShadowed],
                  quantiles_text(total).c_str(), quantiles_text(c.w + kHistAt).c_str(), quantiles_text(c.w + kHistAt + kBins).c_str(), quantiles_text(c.w + kHistAt + 2 * kBins).c_str(),
                  quantiles_text(c.w + kHistAt + 3 * kBins).c_str(), static_cast<double>(s.factor_used), s.factor_knob ? "the knob" : "measured", mean_luma(c, kCntGameLuma, kCntGameN),
                  quantiles_text(c.w + kAmbHistAt).c_str(), quantiles_text(c.w + kCubeHistAt).c_str(), fog_before, fog_after, fog_before > 0.0 ? fog_after / fog_before : 0.0, c.w[kCntFogAfterN],
                  c.w[kCntFogBeforeN], c.w[kCntWritten], c.w[kCntPaths], c.w[kCntSkyHit], s.accumulated, s.cap, s.held, s.resets[1], s.resets[2], s.resets[3], s.resets[4], s.resets[5], s.resets[6]);
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: lights %s (%d candidates, %u game lamps%s, %u in the grid%s): %u pixels with a light kept, %u with candidates none of which reached them, %u shadow rays, %u pixels on an emitter's own surface (the game's colour stays), "
                      "\nvk: rt path: the lantern lights' pass stood aside %u frames; bounce %s%s: %u rays met a surface (%u sun rays, %u light rays; colour from a residual %u, a texture %u, the mean albedo %u)",
                      s.lights ? "on" : "off", s.cands, s.game_lamps, s.list ? "" : " (no list)", s.grid_lights, s.grid ? "" : " (no grid)", c.w[kCntLightPicks], c.w[kCntLightNone], c.w[kCntLightRays], c.w[kCntEmissive],
                      s.di_aside, s.bounce ? "on" : "off", s.bounce ? (s.hit_pipe ? ", hits by the game's textures" : (std::string(", hits by the mean albedo (") + s.hit_why + ")").c_str()) : "", c.w[kCntBounceHit],
                      c.w[kCntBounceSun], c.w[kCntBounceLight], c.w[kCntHitRecord], c.w[kCntHitTexture], c.w[kCntHitMean]);
    at = static_cast<int>(std::strlen(buf));
    if (s.probe_x >= 0.0f && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        // the pixel probe: what the guides hold at the pixel and the game's own colour there (the covered pixels keep the game's colour out of the picture: the mode's colour is albedo x light)
        const uint32_t w0 = c.w[kCntProbe];
        const auto f = [&](uint32_t bits) { float x; std::memcpy(&x, &bits, sizeof x); return static_cast<double>(x); };
        const auto b8 = [&](uint32_t word, int at8) { return static_cast<double>((word >> at8) & 255u) / 255.0; };
        if ((w0 & 1u) == 0u)
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%svk: rt path: probe pixel (%.3f, %.3f): the sky or not drawn this frame", "\n", static_cast<double>(s.probe_x), static_cast<double>(s.probe_y));
        else
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                          "%svk: rt path: probe pixel (%.3f, %.3f): flags %u (shading 1, albedo 2, F0 fixed 4, order guess 8, F0 read 16), roughness %.3f, %s; guide albedo %.3f %.3f %.3f, F0 %.3f %.3f %.3f; the game's own colour %.4g %.4g %.4g",
                          "\n", static_cast<double>(s.probe_x), static_cast<double>(s.probe_y), (w0 >> 8) & 255u, b8(w0, 16), (w0 >> 24) & 1u ? "covered (the mode lights it)" : "not covered (the game's colour stays)", b8(c.w[kCntProbe + 4], 0), b8(c.w[kCntProbe + 4], 8),
                          b8(c.w[kCntProbe + 4], 16), b8(c.w[kCntProbe + 5], 0), b8(c.w[kCntProbe + 5], 8), b8(c.w[kCntProbe + 5], 16), f(c.w[kCntProbe + 1]), f(c.w[kCntProbe + 2]), f(c.w[kCntProbe + 3]));
        at = static_cast<int>(std::strlen(buf));
        if (at > 0 && static_cast<size_t>(at) < sizeof buf) {
            if (!s.eye_hit) {
                std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: probe pixel sees: the eye's ray met no instance there (the sky, an instance of mask 0 that no ray takes, or nothing drawn); the guided draw's program is not kept by the guides (lateprobe lists the unguided draws by program)");
            } else if (!s.eye_known) {
                std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: probe pixel sees: instance %u of the top level at %.2f m, material slot %u; the scene does not know what made it yet (placed before the probe was on: it is placed again within a frame or two); the guided draw's program is not kept by the guides",
                              s.eye_instance, static_cast<double>(s.eye_distance), s.eye_slot);
            } else {
                const char* const kind = s.eye_kind == 's' ? "skinned" : s.eye_kind == 't' ? "terrain" : s.eye_kind == 'c' ? "shadow cascade" : s.eye_kind == 'l' ? "late" : "static";
                std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                              "\nvk: rt path: probe pixel sees: instance %u of the top level at %.2f m, instance mask %#x, class %s, material slot %u, program %016llx (glassprog=%016llx), geometry %016llx, %u triangles; the guided draw's program is not kept by the guides (lateprobe lists the unguided draws by program)",
                              s.eye_instance, static_cast<double>(s.eye_distance), s.eye_mask, kind, s.eye_slot, static_cast<unsigned long long>(s.eye_program), static_cast<unsigned long long>(s.eye_program), static_cast<unsigned long long>(s.eye_geometry), s.eye_triangles);
            }
            if (s.eye_hit) {
                const int n = static_cast<int>(std::strlen(buf));
                const auto fl = [&](uint32_t bits) { float x; std::memcpy(&x, &bits, sizeof x); return static_cast<double>(x); };
                std::snprintf(buf + n, sizeof buf - static_cast<size_t>(n), "; the slot's emission record: %.4f %.4f %.4f alpha %.0f (0 none, 1 or 2 the glow family's mean, 3 a window class that is on), the measured mean's luminance %.4f",
                              fl(c.w[kCntProbeRec]), fl(c.w[kCntProbeRec + 1]), fl(c.w[kCntProbeRec + 2]), fl(c.w[kCntProbeRec + 3]), fl(c.w[kCntProbeRec + 4]));
            }
            at = static_cast<int>(std::strlen(buf));
        }
        if (at > 0 && static_cast<size_t>(at) < sizeof buf) {   // (the same ray with the shadow-only classes: a coplanar copy that carries another slot is what shows a pane in triangles)
            if (s.eye2_hit)
                std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%svk: rt path: probe pixel, the same ray with the shadow-only classes (0x88): instance %u at %.2f m, material slot %u (%s)", "\n", s.eye2_instance, static_cast<double>(s.eye2_distance), s.eye2_slot,
                              s.eye_hit && s.eye2_slot != s.eye_slot ? "ANOTHER slot than the camera's instance: a coplanar copy with a slot of its own" : "the camera's slot");
            else
                std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%svk: rt path: probe pixel, the same ray with the shadow-only classes (0x88): meets nothing", "\n");
            at = static_cast<int>(std::strlen(buf));
        }
        if (!s.eye_sources.empty() && at > 0 && static_cast<size_t>(at) < sizeof buf) {
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: probe pixel sees: instance %u was %s", s.eye_instance, s.eye_sources.c_str());
            at = static_cast<int>(std::strlen(buf));
        }
        if (!s.sun_lines.empty() && at > 0 && static_cast<size_t>(at) < sizeof buf) {
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%s", s.sun_lines.c_str());
            at = static_cast<int>(std::strlen(buf));
        }
    }
    if (s.emission && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: the light is made of %s: emission of the materials (the record's mean, a path that lands on a glowing surface takes it): %u hits carried one, %.4f on average (each held to 4 for the average; after the clamp of %.0f), the largest %.4f (a firefly's source: emisclamp); "
                      "%u covered pixels showed their own surface's emission",
                      s.lights ? "the stand-in lights and the emission" : "the emission alone, no lights", c.w[kCntEmitHits], c.w[kCntEmitHits] ? static_cast<double>(c.w[kCntEmitSum]) / 1024.0 / c.w[kCntEmitHits] : 0.0, static_cast<double>(s.emis_clamp),
                      static_cast<double>(c.w[kCntEmitMax]) / 1024.0, c.w[kCntEmitPixels]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.emission && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        const uint32_t eyed = c.w[kCntEyeNone] + c.w[kCntEyeZero] + c.w[kCntEyeGlow] + c.w[kCntEyeWin];
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: what the eye ray found at the covered pixels that were asked (%u): no instance %u, a slot with no emission record %u, a glow-family record %u, a window record (alpha 3) %u; %u pixels the game shows bright (over 0.15; that is everything the game lights brightly, the street by its lamps included) had no record, %u pixels (game colour over 0.04) on a light's own surface keep the game's colour; "
                      "path hits by kind: %u on a glow-family slot, %u on a window slot (%u of them with no measured mean: the slot was not on the screen lately); window slots: %u flagged alpha 3, %u measured this frame, %u hold a mean, their mean luminance %.4f",
                      eyed, c.w[kCntEyeNone], c.w[kCntEyeZero], c.w[kCntEyeGlow], c.w[kCntEyeWin], c.w[kCntEyeBright], c.w[kCntKeptOnEmitter], c.w[kCntHitGlow], c.w[kCntHitWin], c.w[kCntHitWinZero], c.w[kCntWinFlagged], c.w[kCntWinMeasured], c.w[kCntWinHeld],
                      c.w[kCntWinHeld] ? static_cast<double>(c.w[kCntWinMean]) / 1024.0 / c.w[kCntWinHeld] : 0.0);
        at = static_cast<int>(std::strlen(buf));
        if (!s.slot_report.empty() && static_cast<size_t>(at) < sizeof buf) {
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: the records beside the game's picture (slots on the screen, the most pixels first: the stored record rgb alpha, what the game shows at their pixels, the ratio of their luminances): %s", s.slot_report.c_str());
            at = static_cast<int>(std::strlen(buf));
        }
        if (!s.bright_top.empty() && static_cast<size_t>(at) < sizeof buf) {
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%svk: rt path: the bright covered pixels with no emission record, by the program of their instance (the last sixteen frames' pixels, top five): %s", "\n", s.bright_top.c_str());
            at = static_cast<int>(std::strlen(buf));
        }
    }
    if (s.sunacc > 1 && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        const double all = static_cast<double>(c.w[kCntSunReused]) + c.w[kCntSunFresh] + c.w[kCntSunSkinned];
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: the sun's history (sunacc=%d: a running mean of at most that many frames, 6 where the pixel moved a texel): %u covered pixels took history (%.1f %%), %u started afresh (a new surface, the first frame), %u are in a skinned caster's shadow and keep none",
                      s.sunacc, c.w[kCntSunReused], all > 0.0 ? 100.0 * c.w[kCntSunReused] / all : 0.0, c.w[kCntSunFresh], c.w[kCntSunSkinned]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.sun_cards == 3 && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: suncards=offscreen: %u second rays of the shadow-only classes traced, %u hit outside what the camera shows (blocked), %u inside (the camera's own card is the first ray's: stepped over)", c.w[kCntOffRays], c.w[kCntOffCounted], c.w[kCntOffIgnored]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.emission && s.emit_full && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        const double px = c.w[kCntEmitFull];
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: the emitters' direct light at the pixel, full size (emitfull on, glow strength %.2f, diffuse history %d frames, highlight %d): %u pixels asked, %u gave nothing, %u shadow rays, %u reached the point (%.1f %%); light added a pixel on average %.4f diffuse (before the albedo) and %.4f highlight (held to 4); "
                      "%u pixels shadowed by a skinned caster alone keep no history, %u took diffuse history; the half-size primary vertex samples none (it added %u in light x 1024 where this term is off), the bounce vertices %u; the term's cost is in the full-size pass: write emitfull=0 live and read the pass's time",
                      static_cast<double>(s.glow_strength), s.emit_acc, s.emit_hl, c.w[kCntEmitFull], c.w[kCntEmitFull + 1], c.w[kCntEmitFull + 2], c.w[kCntEmitFull + 3], c.w[kCntEmitFull + 2] ? 100.0 * c.w[kCntEmitFull + 3] / c.w[kCntEmitFull + 2] : 0.0,
                      px > 0.0 ? c.w[kCntEmitFull + 4] / 1024.0 / px : 0.0, px > 0.0 ? c.w[kCntEmitFull + 5] / 1024.0 / px : 0.0, c.w[kCntEmitFull + 6], c.w[kCntEmitFull + 7], c.w[kCntEmitSamplePrimary], c.w[kCntEmitSampleBounce]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.mat_occ && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: the game's ambient occlusion (matocc on: the red of its light mask at the pixel multiplies the light that comes by the sky and by bounces): %u primary surfaces took it, its red %.3f on average (1 is none)",
                      c.w[kCntOcc], c.w[kCntOcc] ? c.w[kCntOcc + 1] / 1024.0 / c.w[kCntOcc] : 1.0);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.emission && s.emit_full && s.emit_anim && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: the emitters' history follows the lights' animation (emitanim on): of %u pixels that had the record to compare, %u were rescaled by the change of the lights' emission (%.3f times on average), %u fell back to a short history because a light or the pixel moved",
                      c.w[kCntEmitAnim + 3], c.w[kCntEmitAnim], c.w[kCntEmitAnim] ? c.w[kCntEmitAnim + 1] / 1024.0 / c.w[kCntEmitAnim] : 0.0, c.w[kCntEmitAnim + 2]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.emission && s.emit_full && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        const double hp = c.w[kCntEmitHist];
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: the emitters' full-size histories (camera %s, histfetch %s, diffuse cap %d, highlight cap %d, reuse cap %d): %u pixels, the diffuse history %.1f frames long on average with %.1f %% of the pixels at the cap, the highlight's %.1f with %.1f %% at its cap; "
                      "the kept light of the frame before was among the candidates of %u pixels (%.1f %%), chosen again by %u, boosted as lit for %u",
                      s.camera_moved ? "moving" : "standing", s.hist_bilinear ? "bilinear" : "nearest", s.emit_acc, s.emit_hl, s.emit_reuse, c.w[kCntEmitHist], hp > 0.0 ? c.w[kCntEmitHist + 1] / hp : 0.0, hp > 0.0 ? 100.0 * c.w[kCntEmitHist + 2] / hp : 0.0,
                      hp > 0.0 ? c.w[kCntEmitHist + 3] / hp : 0.0, hp > 0.0 ? 100.0 * c.w[kCntEmitHist + 4] / hp : 0.0, c.w[kCntEmitHist + 5], hp > 0.0 ? 100.0 * c.w[kCntEmitHist + 5] / hp : 0.0, c.w[kCntEmitHist + 6], c.w[kCntEmitHist + 7]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.emission && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        const double asked = c.w[kCntEmitSampleReceivers];
        const double sum = static_cast<double>(c.w[kCntEmitSampleSum]);
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: emissive sampling (emitsample %s, %d candidates): %u receivers asked, %.1f candidates each with triangles (the cell's emissive list, all of it when it has no more than the candidates), %u found no candidate in their cell's list although the list holds lights (the cell lists' reach, cut by the picture's level), %u of them had an emissive list longer than the %d drawn (%.1f %%); %u shadow rays, %u reached the point; "
                      "light added %.4f a receiver on average (held to 4), by what the kept light radiates by: %.1f %% records with a texture's mean, %.1f %% estimates (records made from the fold, not a texture's mean), %.1f %% bulbs, %.1f %% flames; %.1f %% at bounce hits; kept points refused before the ray: %u on the emitter's back face, %u on the receiver's far side",
                      s.emit_sample ? "on" : "off", s.emit_cands, c.w[kCntEmitSampleReceivers], asked > 0.0 ? c.w[kCntEmitSampleCands] / asked : 0.0, c.w[kCntEmitSampleNone], c.w[kCntEmitSampleMany], s.emit_cands,
                      asked > 0.0 ? 100.0 * c.w[kCntEmitSampleMany] / asked : 0.0, c.w[kCntEmitSampleRays], c.w[kCntEmitSampleLit], asked > 0.0 ? sum / 1024.0 / asked : 0.0, sum > 0.0 ? 100.0 * c.w[kCntEmitSrc] / sum : 0.0,
                      sum > 0.0 ? 100.0 * c.w[kCntEmitSrc + 1] / sum : 0.0, sum > 0.0 ? 100.0 * c.w[kCntEmitSrc + 2] / sum : 0.0, sum > 0.0 ? 100.0 * c.w[kCntEmitSrc + 3] / sum : 0.0, sum > 0.0 ? 100.0 * c.w[kCntEmitSampleBounce] / sum : 0.0, c.w[kCntEmitSrc + 4], c.w[kCntEmitSrc + 5]);
        at = static_cast<int>(std::strlen(buf));
        if (static_cast<size_t>(at) < sizeof buf) {
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%svk: rt path: emissive shadow rays by the kind of light, traced / reached the point: bulbs %u / %u, panes %u / %u, glass %u / %u, windows %u / %u; candidates drawn that had no triangles %u, no emission %u, a target of nothing while they radiate (the receiver's side, the cut) %u",
                          "\n", c.w[kCntShadowKind], c.w[kCntShadowKind + 4], c.w[kCntShadowKind + 1], c.w[kCntShadowKind + 5], c.w[kCntShadowKind + 2], c.w[kCntShadowKind + 6], c.w[kCntShadowKind + 3], c.w[kCntShadowKind + 7], c.w[kCntShadowKind + 8], c.w[kCntShadowKind + 9], c.w[kCntShadowKind + 10]);
            at = static_cast<int>(std::strlen(buf));
        }
        if (static_cast<size_t>(at) < sizeof buf) {   // (ours, not #727's: a pane passes light: what the window panes were judged: kCntPaneRoom, kCntPaneOpen, unknown in the open word's top byte)
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: window panes judged (pane passes light, windowshare), by the receiver's side: near side outdoors (sky overhead: the far side is a room, the game's glow) %u, near side closed in (a ceiling over it: the far side is the outdoors, the sun and the sky) %u, undecided (no sky overhead but a ray over the hemisphere escapes: the room's record) %u",
                          c.w[kCntPaneRoom], c.w[kCntPaneOpen] & 0xffffffu, c.w[kCntPaneOpen] >> 24);
            at = static_cast<int>(std::strlen(buf));
        }
        if (static_cast<size_t>(at) < sizeof buf) {   // (ours, not #727's: a pane's own surface and its twins are crossed: the rays that reached it only by that (the old end 30 cm out stopped them), those stopped by a real blocker)
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: window panes' rays cross the pane's own surface and its twins (within %.2f m of its plane, inside its bounds): shadow rays to the pane that reached it through twins %u (stopped by a twin before this), stopped by a real blocker %u; the sun's rays from a pane's far face that reached the sky through twins %u, stopped by a real blocker %u",
                          0.22, c.w[kCntPaneTwin], c.w[kCntPaneTwin + 1], c.w[kCntPaneTwin + 2], c.w[kCntPaneTwin + 3]);
            at = static_cast<int>(std::strlen(buf));
        }
        if (static_cast<size_t>(at) < sizeof buf) {   // (ours, the EMISSION GUIDE: the covered pixels that took the guide's emission as their own, of the pixels with every guide; those held to the hard bound; the word that switches it)
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%svk: rt path: emission guide (emitguide=%d): %u pixels took the emission their program stored, %.2f %% of the %u pixels with every guide (mean luminance %.3f), %u of them held to the hard bound of 16; a WRONG residual term shows here first: a share of the pixels in the tens of percent, or a mean that does not move with the burn or the glow",
                          "\n", s.emit_guide ? 1 : 0, c.w[kCntEmitGuide], c.w[kCntFull] ? 100.0 * c.w[kCntEmitGuide] / c.w[kCntFull] : 0.0, c.w[kCntFull], c.w[kCntEmitGuide] ? static_cast<double>(c.w[kCntEmitGuide + 1]) / 1024.0 / c.w[kCntEmitGuide] : 0.0, c.w[kCntGuideBound]);
            at = static_cast<int>(std::strlen(buf));
        }
        if (static_cast<size_t>(at) < sizeof buf) {   // (ours, sunpass: the sun's rays that crossed an opening's instance, and the pane samples that dropped the sun's part)
            std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%svk: rt path: the sun through openings (sunpass=%d): %u sun rays crossed an opening's instance (a sample of one pixel in sixteen, counted x 16), %u pane samples dropped the sun's part of their far-face term",
                          "\n", s.sun_pass ? 1 : 0, c.w[kCntSunPassed], c.w[kCntSunDropped]);
            at = static_cast<int>(std::strlen(buf));
        }
    }
    if (s.emission && s.emis_measure && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: measured emission (the game's own colour at a glowing slot's pixels, a running mean a slot): %u slots of #727's glow family were measured this frame; their records' mean luminance %.3f, the measured %.3f (ratio %.2f: if they agree "
                      "the measurement can replace the record everywhere)",
                      c.w[kCntEmitCmpN], c.w[kCntEmitCmpN] ? static_cast<double>(c.w[kCntEmitRec]) / 256.0 / c.w[kCntEmitCmpN] : 0.0, c.w[kCntEmitCmpN] ? static_cast<double>(c.w[kCntEmitMeas]) / 256.0 / c.w[kCntEmitCmpN] : 0.0,
                      c.w[kCntEmitRec] ? static_cast<double>(c.w[kCntEmitMeas]) / c.w[kCntEmitRec] : 0.0);
        at = static_cast<int>(std::strlen(buf));
    }
    if (c.w[kCntAlphaCand] > 0 && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: the sun's cut-out candidates: %u met; %u confirmed solid for want of bits (no table entry, a level or a triangle out of range, past the cap of 64, no word: a card whose bits are not baked), "
                      "%u decided by the bits with no exact row, %u with an exact row and no texture the table could lend (the bits decided)",
                      c.w[kCntAlphaCand], c.w[kCntAlphaNoBits], c.w[kCntAlphaNoExact], c.w[kCntAlphaNoTex]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.layer_real > 0 && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: surface layers (class 1) that stored into the real guides, over the surface under them (layerguides): %llu draws since the start; the pixels they painted over a guided surface are the late rule's 'painted by a guided draw after the copy' above, left to the mode", static_cast<unsigned long long>(s.layer_real));
        at = static_cast<int>(std::strlen(buf));
    }
    if (!s.guide_sets.empty() && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%s", ("\nvk: rt path: guide image sets made since the start, by scene size (each stays at one when the guides follow the main scene alone): " + s.guide_sets).c_str());
        at = static_cast<int>(std::strlen(buf));
    }
    if (!s.unguided_report.empty() && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "%s", ("\nvk: rt path: opaque draws into the scene of programs with no guide stores (their pixels stay the game's own lit colour, the mode lights none of them), by program and draws since the last status: " + s.unguided_report).c_str());
        at = static_cast<int>(std::strlen(buf));
    }
    if (!s.water_report.empty() && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\n%s", s.water_report.c_str());
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.late_copy && !s.surface_programs.empty() && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: the blended lit draws of the scene since the last status, by program (a decal: depth tested and not written; a depth-writing alpha layer): %s", s.surface_programs.c_str());
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.late_copy && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: late layers (latecopy): the scene's colour was copied before the first late draw in %u frames, %u frames had a guided draw after it and are left as they are; of %u covered pixels looked at, %u changed (%u scaled by final over before, "
                      "%u with the difference added); surface layers (latesurface %d): %u pixels painted by a decal (a blended lit draw that paints over the depth) and %u by a depth-writing alpha layer were taken by the ratio rule in both directions, their game lighting not carried over; lateguide %s: %u copies taken again after a guided draw (since the start), %u pixels painted by a guided draw after the last copy left to the mode",
                      s.late_copies, s.late_dirty, c.w[kCntLateSeen], c.w[kCntLateChanged], c.w[kCntLateRatio], c.w[kCntLateAdd], s.late_surface, c.w[kCntLateSurface], c.w[kCntLateWriting], s.late_guide ? "on" : "off", s.late_recopies, c.w[kCntLateReguided]);
        at = static_cast<int>(std::strlen(buf));
    }
    if (s.lights && at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: the lights' effect: of the %u pixels with a light kept, %u gave at least %.1f %% of the pixel's own colour (the floor, or a hundredth with none), %u were left out by the floor (lightfloor %.4f), "
                      "%u kept lights under the cut were not traced, by chance (lightcut %.3f), %u shadow rays went to a point of a real pane (panes=%s)",
                      c.w[kCntLightPicks], c.w[kCntLightGave], 100.0 * static_cast<double>(s.lights_floor_share > 0.0f ? s.lights_floor_share : 0.01f), c.w[kCntLightFloored], static_cast<double>(s.lights_floor_share),
                      c.w[kCntLightCut], static_cast<double>(s.lights_cut_share), c.w[kCntLightPane], s.panes_point ? "point" : "centre");
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: per-pixel reset %s: %u pixels restarted by a changed distance, normal or albedo, %u cut short beside one that restarted, %u cut short by a change of the game's own colour",
                      s.movers ? "on" : "off", c.w[kCntMoved], c.w[kCntNear], c.w[kCntLumaShort]);
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: paths of up to %d bounces: %u rays met a surface past the first, the roulette ended %u paths and let %u go on (%.1f %%), specular ray %s: %u rays, %u met a surface; about %.2f rays a covered pixel; hit distances: diffuse %.2f m on average over %u hits, specular %.2f m over %u",
                      s.depth, c.w[kCntBounceMore], c.w[kCntRouletteKilled], c.w[kCntRouletteKept],
                      c.w[kCntRouletteKilled] + c.w[kCntRouletteKept] ? 100.0 * c.w[kCntRouletteKept] / (c.w[kCntRouletteKilled] + c.w[kCntRouletteKept]) : 0.0, s.spec ? "on" : "off", c.w[kCntSpecRays], c.w[kCntSpecMet],
                      c.w[kCntWritten] ? static_cast<double>(c.w[kCntPaths] + c.w[kCntBounceSun] + c.w[kCntBounceLight]) / c.w[kCntWritten] : 0.0,
                      c.w[kCntSkyHit] ? 0.01 * c.w[kCntDiffDist] / c.w[kCntSkyHit] : 0.0, c.w[kCntSkyHit], c.w[kCntSpecMet] ? 0.01 * c.w[kCntSpecDist] / c.w[kCntSpecMet] : 0.0, c.w[kCntSpecMet]);
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\nvk: rt path: the levers and the sun's rays%s", levers_text(s).c_str());
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: motion (camera %s): %u covered pixels have their place on the screen in the frame before, %u of them (%.1f %%) the same surface there, %u moved by over half a texel (%.2f texels on average)",
                      s.camera_moved ? "moved" : "still", c.w[kCntMotionOn], c.w[kCntMotionOk], c.w[kCntMotionOn] ? 100.0 * c.w[kCntMotionOk] / c.w[kCntMotionOn] : 0.0, c.w[kCntMotionMoved],
                      c.w[kCntMotionMoved] ? c.w[kCntMotionShift] / (16.0 * c.w[kCntMotionMoved]) : 0.0);
    at = static_cast<int>(std::strlen(buf));
    if (at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: images: %u made, %u freed, %u waiting to be freed; %.1f MB held, %.1f MB waiting; bindless table of the hit records: %u of %u slots in use, %llu given, %llu let go, the table full %llu times, %llu textures refused, %llu stale\nvk: rt path: memory: the sun moves %.5f degrees a frame and its colour %.6f of itself (smoothed); the accumulation may remember %u of at most %u frames; %u frames it was held below that, "
                      "%u frames the sun changed with no restart, %u small changes of the lights cut it to %u frames; restarts for a jump of the sun (over %.1f degrees or a colour component %.0f %% of itself away) %u, "
                      "of the lights (a switch, a list appearing or going, or a count by over a quarter) %u",
                      s.imgs_made, s.imgs_freed, s.imgs_pending, static_cast<double>(s.bytes_live) / 1048576.0, static_cast<double>(s.bytes_pending) / 1048576.0, s.bl_used, s.bl_capacity, static_cast<unsigned long long>(s.bl_given),
                      static_cast<unsigned long long>(s.bl_expired), static_cast<unsigned long long>(s.bl_full), static_cast<unsigned long long>(s.bl_refused), static_cast<unsigned long long>(s.bl_stale),
                      static_cast<double>(s.drift_angle) * 57.29577951, static_cast<double>(s.drift_colour), s.memory_cap, s.cap, s.capped_frames, s.sun_drifts, s.light_cuts, kLightsKeep, static_cast<double>(kSunJump) * 57.29577951,
                      static_cast<double>(kColourJump) * 100.0, s.resets[3], s.resets[6]);
    at = static_cast<int>(std::strlen(buf));
    if (s.denoise && !s.nrd.empty() && at > 0 && static_cast<size_t>(at) < sizeof buf)
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at), "\n%s", s.nrd.c_str());
    else if (s.denoise && at > 0 && static_cast<size_t>(at) < sizeof buf) {
        const double cov = c.w[kCntPdCovered] ? c.w[kCntPdCovered] : 1.0;
        std::snprintf(buf + at, sizeof buf - static_cast<size_t>(at),
                      "\nvk: rt path: denoiser on (%d filter steps): %u covered pixels, diffuse history carried for %.1f %% (mean length %.1f frames), specular found at the virtual place for %.1f %% and at the surface's own for %.1f %%, none for %.1f %% (mean length %.1f), "
                      "%u samples cut as fireflies",
                      s.dn_passes, c.w[kCntPdCovered], 100.0 * c.w[kCntPdReused] / cov, c.w[kCntPdDiffLength] / cov, 100.0 * c.w[kCntPdSpecVirtual] / cov, 100.0 * c.w[kCntPdSpecSurface] / cov, 100.0 * c.w[kCntPdSpecNone] / cov,
                      c.w[kCntPdSpecLength] / cov, c.w[kCntPdClamped]);
    }
    return buf;
}

inline constexpr size_t kLineMost = 900;
/// The status line's lines, for the log: one logf each
inline std::vector<std::string> status_lines(const Snapshot& s, const Counts& c) {
    const std::string all = status_line(s, c);
    std::vector<std::string> lines;
    const std::string rows = s.refl_rows.empty() ? std::string() : "vk: rt path: " + s.refl_rows + "; reflskip " + (s.refl_skip ? "on: a lit draw whose pixels the mode lights (it stores guides) does not trace its reflection while the picture is shown; the water and glass (blended) do, with the rows above" :
                                                                                                                                  "off: every lit draw traces its own reflection, the mode overwrites those of the pixels it lights") + "; " + std::to_string(s.refl_skipped) + " lit draws had theirs skipped since the start";
    size_t from = 0;
    while (from <= all.size()) {
        size_t to = all.find('\n', from);
        if (to == std::string::npos) to = all.size();
        if (to > from) lines.push_back(all.substr(from, to - from));
        if (lines.size() == 1 && !rows.empty() && to > from && from == 0) lines.push_back(rows);   // (the first line is the mode's: the reflections' rows come right after it)
        from = to + 1;
    }
    return lines;
}

}  // namespace mkwvk::rt_pt
