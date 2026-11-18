// The reflection buffer's pure rules (vk_rt_refl_buf.cpp, shaders/rt_refl_buf_lookup.frag, shaders/rt_refl_buf_trace.comp, docs/ray-tracing.md, Reflection buffer): the switches, what a request
// holds and how it is packed, the checks a lookup makes of what the buffer holds, the counters' words and the status line. Ours, not #727's. Nothing of Vulkan here, so that
// tests/test_rt_refl_buf.py can build and run it without the game. The shaders have the same arithmetic written the same way (the test compares the text where it can).
//
// THE WAY (RX_VK_RT_REFL_WAY=inline|buffer, read once at the start): inline is #727's lookup, a ray query in every lit fragment (vk_rt_refl.cpp, rt_refl_lookup.frag); buffer is ours: the lit
// programs store a REQUEST (the ray's origin, its vector, the roughness, flags) into storage images and read what a compute pass traced for the frame before from a buffer, one texel, by the
// surface's own reprojection. Unset: inline, until the pass is measured.
//
// A REQUEST, stored by the lit fragment (one per pixel, only where the roughness is under its limit):
//   req0  RGBA32UI  xyz: the ray's origin in the world (float bits), w: packSnorm2x16(octahedral(vector))
//   req1  RGBA8     x: the roughness, y: the flags byte over 255 (below), zw: the geometric normal, octahedral, mapped from -1..1 to 0..1
//   A pixel no lit fragment wrote has all of it 0: flags 0 is "no request". Each request carries its own fragment depth (the origin is the place from gl_FragCoord.z), so a draw
//   that is not in the depth pre-pass (the water) has all it needs.
// WHAT THE PASS WRITES for each request (the buffers' size: the scene's, or half of it):
//   buf   RGBA16F  rgb: the radiance found times its share a, a: the share against the game's own lookup (0: nothing found)
//   buf2  RGBA16F  x: the hit's distance, y: the reflecting surface's view depth in the camera the requests were stored in (0: no request here), zw: the request's vector, octahedral
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace mkwvk::rt_refl_buf {

// ---- the switches --------------------------------------------------------------------------------------------------------------------------------------------------------

enum class Way : uint8_t { kInline, kBuffer };
/// RX_VK_RT_REFL_WAY: `buffer`; anything else (and unset) is inline
inline Way way_from(const char* text) { return text && !std::strcmp(text, "buffer") ? Way::kBuffer : Way::kInline; }
inline const char* way_name(Way way) { return way == Way::kBuffer ? "buffer" : "inline"; }

/// RX_VK_RT_REFL_SIZE: the pass's size against the scene's. full (the default): a thread a pixel, the quad sharing's rule; half: a thread a 2 x 2 block, the block's first pixel's request
enum class Size : uint8_t { kFull, kHalf };
inline Size size_from(const char* text) { return text && !std::strcmp(text, "half") ? Size::kHalf : Size::kFull; }
inline int size_div(Size size) { return size == Size::kHalf ? 2 : 1; }
inline const char* size_name(Size size) { return size == Size::kHalf ? "half" : "full"; }
inline uint32_t size_of(uint32_t scene, int div) { return (scene + static_cast<uint32_t>(div) - 1) / static_cast<uint32_t>(div); }

/// RX_VK_RT_REFL_BUF_VECTOR=<degrees>: how far the vector of the request the buffer answers may be from this pixel's before the answer is not taken (weight 1 up to half of it, 0 at it). With the
/// virtual position (below) the camera's own turn of a mirror's vector is accounted for, what is left is the surface's own change from one frame to the next (rippled water)
constexpr float kVectorDegrees = 10.0f;
inline float vector_degrees_from(const char* text) {
    const double v = text && *text ? std::atof(text) : 0.0;
    return v >= 0.5 && v <= 90.0 ? static_cast<float>(v) : kVectorDegrees;
}
/// RX_VK_RT_REFL_BUF_VIRTUAL=<0|1> (1): the buffer is read where the reflection's IMAGE was a frame ago, not where the reflecting surface was: the virtual position, the eye along the view ray for the
/// distance to the surface plus the hit's distance the buffer holds, through the requests' camera. Exact for a flat mirror and a camera that moves; with 0 the surface's own place is taken
/// RX_VK_RT_REFL_BUF_SEARCH=<0..3> (2): where the texel read does not hold a request whose vector is near this pixel's, the (2 n + 1) x (2 n + 1) texels round it are looked at, the best
/// vector within the surface wins. A rippled surface's vectors differ from one pixel to the next by more than a frame's change, so a neighbour's request answers what the same pixel's does not
constexpr int kSearchMax = 3, kSearchDefault = 2;
/// The words the buffer way reads from RX_VK_RT_REFL_CTL (it reads the file itself, once a frame, and takes only its own words; #727's read_ctl takes the others): virtual=0|1, search=<n>,
/// vector=<degrees>, and the hit's colour (stage 4): hit=0|1|2 (off, on, on without the one-texture guess), hitlights=0|1 (the grid's lights at the hit), hitrays=<n> (the lights that get a
/// shadow ray, the heaviest first), hitsteps=<ops> (the longest residual run), hitlod=<levels>
struct Live {
    float vector_deg = kVectorDegrees;
    int search = kSearchDefault;
    bool virtual_on = true;
    int hit = 1, hit_lights = 2,   // (hit_lights: 0 none, 1 the grid's heaviest lights (the lantern pass's estimator), 2 the path-traced mode's own estimator when the mode runs, the grid's otherwise)
         hit_rays = 1, hit_steps = 128;
    bool hit_seed = true;      // (hitseed=0|1: the mode's estimator at a hit draws its light and point from the hit's place alone (1, default: no flicker) or from each frame's noise (0, as the mode's own pixels, which accumulate))
    float hit_bound = 0.0f;   // (the lights at a hit count in the bound near.w puts on its light: no brighter than this times that bound, 0 none: the grid's lights are not the picture's, and a hit the eye sees dark was lit orange)
    float hit_rough = 0.35f, hit_floor = 0.05f;   // (the lights at a hit only for a reflecting surface under this roughness; a light under this share of the hit's own light is passed over)
    int hit_walk = 12;                            // (the most lights of a cell looked at)
    bool hit_pipe = false;   // (the hit pass's pipeline even with the hit's colour and the lights both off: to time what the variant costs by itself)
    float hit_lod = 0.0f;
};
inline Live live_from_env() {
    Live l;
    const char* e;
    if ((e = std::getenv("RX_VK_RT_REFL_BUF_VIRTUAL")) && *e) l.virtual_on = std::atoi(e) != 0;
    if ((e = std::getenv("RX_VK_RT_REFL_BUF_SEARCH")) && *e) l.search = std::min(std::max(std::atoi(e), 0), kSearchMax);
    if ((e = std::getenv("RX_VK_RT_REFL_HIT")) && *e) l.hit = std::min(std::max(std::atoi(e), 0), 2);
    if ((e = std::getenv("RX_VK_RT_REFL_HIT_LIGHTS")) && *e) l.hit_lights = std::min(std::max(std::atoi(e), 0), 2);
    if ((e = std::getenv("RX_VK_RT_REFL_HIT_PIPE")) && *e) l.hit_pipe = std::atoi(e) != 0;
    if ((e = std::getenv("RX_VK_RT_REFL_HIT_LIGHT_ROUGH")) && *e) l.hit_rough = std::min(std::max(static_cast<float>(std::atof(e)), 0.0f), 1.0f);
    if ((e = std::getenv("RX_VK_RT_REFL_HIT_SEED")) && *e) l.hit_seed = std::atoi(e) != 0;
    if ((e = std::getenv("RX_VK_RT_REFL_HIT_LIGHT_BOUND")) && *e) l.hit_bound = std::min(std::max(static_cast<float>(std::atof(e)), 0.0f), 64.0f);
    if ((e = std::getenv("RX_VK_RT_REFL_HIT_LIGHT_FLOOR")) && *e) l.hit_floor = std::min(std::max(static_cast<float>(std::atof(e)), 0.0f), 4.0f);
    if ((e = std::getenv("RX_VK_RT_REFL_HIT_WALK")) && *e) l.hit_walk = std::min(std::max(std::atoi(e), 1), 32);
    l.vector_deg = [&] {
        const double v = (e = std::getenv("RX_VK_RT_REFL_BUF_VECTOR")) && *e ? std::atof(e) : 0.0;
        return v >= 0.5 && v <= 90.0 ? static_cast<float>(v) : kVectorDegrees;
    }();
    return l;
}
/// One word of the control file: true when it is one of ours (and applied)
inline bool live_word(Live& l, const char* w) {
    const auto value = [&](const char* name) -> const char* {
        const size_t n = std::strlen(name);
        return !std::strncmp(w, name, n) && w[n] == '=' ? w + n + 1 : nullptr;
    };
    const char* v;
    if ((v = value("virtual"))) l.virtual_on = std::atoi(v) != 0;
    else if ((v = value("search"))) l.search = std::min(std::max(std::atoi(v), 0), kSearchMax);
    else if ((v = value("vector"))) {
        const double d = std::atof(v);
        l.vector_deg = d >= 0.5 && d <= 90.0 ? static_cast<float>(d) : kVectorDegrees;
    } else if ((v = value("hit"))) l.hit = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("hitlights"))) l.hit_lights = std::min(std::max(std::atoi(v), 0), 2);
    else if ((v = value("hitpipe"))) l.hit_pipe = std::atoi(v) != 0;
    else if ((v = value("hitlightrough"))) l.hit_rough = std::min(std::max(static_cast<float>(std::atof(v)), 0.0f), 1.0f);
    else if ((v = value("hitseed"))) l.hit_seed = std::atoi(v) != 0;
    else if ((v = value("hitbound"))) l.hit_bound = std::min(std::max(static_cast<float>(std::atof(v)), 0.0f), 64.0f);
    else if ((v = value("hitfloor"))) l.hit_floor = std::min(std::max(static_cast<float>(std::atof(v)), 0.0f), 4.0f);
    else if ((v = value("hitwalk"))) l.hit_walk = std::min(std::max(std::atoi(v), 1), 32);
    else if ((v = value("hitrays"))) l.hit_rays = std::min(std::max(std::atoi(v), 0), 8);
    else if ((v = value("hitsteps"))) l.hit_steps = std::min(std::max(std::atoi(v), 0), 128);
    else if ((v = value("hitlod"))) l.hit_lod = std::min(std::max(static_cast<float>(std::atof(v)), -4.0f), 8.0f);
    else return false;
    return true;
}

/// The chord the vectors' difference is compared with: 2 sin(angle / 2)
inline float chord_of(float degrees) { return 2.0f * std::sin(degrees * 0.017453292519943295f * 0.5f); }

// ---- the request ---------------------------------------------------------------------------------------------------------------------------------------------------------

/// The flags byte (req1.y * 255)
enum : uint32_t {
    kFlagMetal = 1,        // (the program's environment BRDF takes its F0 from the material: armour, water, glass, cloth)
    kFlagBlended = 2,      // (the draw blends: the water, glass, translucents)
    kFlagWater = 4,        // (the draw's program is one of the two water programs)
    kFlagDepthWrite = 8,   // (the draw writes depth: the early fragment tests the store needs may then change what a discard does)
    kFlagNormal = 16,      // (zw hold the geometric normal; else the camera's direction stands in)
    kFlagValid = 128,      // (a request: all that is above is true)
    kFlagDraw = kFlagBlended | kFlagWater | kFlagDepthWrite,   // (what a draw's class sets: the frame block's `kind`)
};
/// The classes of draw a frame block is made for: kFlagDraw's bits, as an index 0..7 (the bits shifted down one)
constexpr uint32_t kClasses = 8;
inline uint32_t class_index(uint32_t draw_flags) { return (draw_flags & kFlagDraw) >> 1; }
inline uint32_t class_flags(uint32_t index) { return (index << 1) & kFlagDraw; }
inline uint32_t draw_flags(bool blended, bool water, bool depth_write) {
    return (blended ? kFlagBlended : 0u) | (water ? kFlagWater : 0u) | (depth_write ? kFlagDepthWrite : 0u);
}
/// The water programs (the program cache's keys: work/rt/research/design-reflection-buffer.md section 2, from Hookshot's census, confirmed in our cache)
constexpr uint64_t kWaterA = 0x51b56e5cab37da1full, kWaterB = 0x77882e71868293d1ull;
inline bool is_water(uint64_t key) { return key == kWaterA || key == kWaterB; }
inline float flags_to_unorm(uint32_t flags) { return static_cast<float>(flags) / 255.0f; }
inline uint32_t flags_of_unorm(float v) { return static_cast<uint32_t>(std::lround(std::min(std::max(v, 0.0f), 1.0f) * 255.0f)) & 0xffu; }

/// Octahedral encoding of a unit vector into -1..1 (the shaders' oct_encode / oct_decode)
struct Vec3 {
    float x, y, z;
};
struct Vec2 {
    float x, y;
};
inline Vec2 oct_encode(Vec3 v) {
    const float s = std::fabs(v.x) + std::fabs(v.y) + std::fabs(v.z);
    v = {v.x / s, v.y / s, v.z / s};
    Vec2 e{v.x, v.y};
    if (v.z < 0.0f) e = {(1.0f - std::fabs(v.y)) * (v.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::fabs(v.x)) * (v.y >= 0.0f ? 1.0f : -1.0f)};
    return e;
}
inline Vec3 oct_decode(Vec2 e) {
    Vec3 v{e.x, e.y, 1.0f - std::fabs(e.x) - std::fabs(e.y)};
    if (v.z < 0.0f) v = {(1.0f - std::fabs(v.y)) * (v.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::fabs(v.x)) * (v.y >= 0.0f ? 1.0f : -1.0f), v.z};
    const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return {v.x / l, v.y / l, v.z / l};
}
/// GLSL's packSnorm2x16 and unpackSnorm2x16
inline uint32_t pack_snorm2x16(Vec2 e) {
    const auto one = [](float v) { return static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::min(std::max(v, -1.0f), 1.0f) * 32767.0f))) & 0xffffu; };
    return one(e.x) | (one(e.y) << 16);
}
inline Vec2 unpack_snorm2x16(uint32_t w) {
    const auto one = [](uint32_t h) { return std::max(static_cast<float>(static_cast<int16_t>(h & 0xffffu)) / 32767.0f, -1.0f); };
    return {one(w), one(w >> 16)};
}

// ---- what a lookup checks of the buffer's answer --------------------------------------------------------------------------------------------------------------------------

/// How a lookup's fragment came out: the outcome image's value (counted by the pass on a sampled frame). 0: no fragment
constexpr uint32_t kOutNone = 0,
                   kOutGate = 1,        // (the roughness is past its limit: no request, the game's lookup)
                   kOutNoBuffer = 2,    // (the pass made no buffer this frame: the first frames, a resize, a camera cut)
                   kOutOffScreen = 3,   // (the surface was not on the screen the buffer was made for)
                   kOutNoRequest = 4,   // (the buffer's texel there holds no request)
                   kOutDepth = 5,       // (its request was of a surface at another depth)
                   kOutVector = 6,      // (its vector is too far from this pixel's)
                   kOutTook = 7,        // (the buffer's answer was taken)
                   kOutMiss = 8,        // (the buffer's answer is "nothing found": the game's lookup stays)
                   kOutSearched = 9,    // (taken from a neighbouring texel's request: the texel read had none that fitted)
                   kOutPlane = 10,      // (requests were there, none on this surface: the reflecting surface's plane test failed)
                   kOutcomes = 11;
/// The reflecting surface's depth in the buffer's camera against the one this pixel's place has there: the same surface (the global illumination's temporal test, rt_gi_temporal.comp)
/// (the virtual position's texel and its neighbours are tested by a plane: the request's place, rebuilt from its depth, must be within 0.03 of the distance and 0.05 m of this pixel's tangent plane)
inline bool plane_agrees(float distance_from_plane, float far, float footprint = 0.0f) { return std::fabs(distance_from_plane) <= 0.03f * far + 0.05f + 1.5f * footprint; }
/// The vector tolerance (a chord) of a pixel of roughness `rough`: the base one (a smooth surface), or the lobe a rough one blurs over, 2 rough^2 times the cone, held at 1 (60 degrees)
inline float vector_tolerance(float base_chord, float rough, float cone) { return std::min(std::max(base_chord, 2.0f * rough * rough * cone), 1.0f); }
inline bool depth_agrees(float stored, float now) { return std::fabs(stored - now) <= 0.05f * now + 0.02f; }
/// The weight of an answer whose vector is `chord` from this pixel's, for the tolerance `tol` (both chords): 1 up to half of it, 0 at it
inline float vector_weight(float chord, float tol) {
    const float t = std::min(std::max((chord - 0.5f * tol) / (0.5f * tol), 0.0f), 1.0f);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

// ---- the counters --------------------------------------------------------------------------------------------------------------------------------------------------------

/// One sampled frame in kSampleEvery has its counters made (the pass counts requests, the lookups store their outcome); read kReadBehind frames later
constexpr uint32_t kSampleEvery = 600, kReadBehind = 5;
/// The counters' buffer's words: the pass's, then the outcomes' histogram from kOutcomeAt
constexpr uint32_t kCntRequests = 0,   // (requests: pixels that hold one)
                   kCntMetal = 1, kCntBlended = 2, kCntWater = 3, kCntDepthWrite = 4,   // (of them, by flag)
                   kCntRays = 5,       // (ray queries the pass made: leaders and pixels that trace their own, a cone's rays each)
                   kCntTaken = 6,      // (requests that took their leader's answer: the quad sharing)
                   kCntMissed = 7,     // (requests whose ray found nothing)
                   kCntSrc = 8,        // (8 .. 15: the hits lit flat, by where their colour came from, kSrc*)
                   kCntEm = 32,   // (ours: 32 .. 39: the mode's estimator at hits: hits that drew, candidates, hits with a light kept, shadow rays, reached, windows left out, own emissions added, luminance x1024)
                   kCntLightRays = 27, kCntLightHits = 28, kCntLightWalked = 29, kCntLightFloored = 30, kCntLightHits2 = 31,   // (the shadow rays of the grid's lights at hits, and the hits that had a light that reaches them)
                   kCntWeight = 40,   // (ours: 40 .. 44: the water's weighting: requests counted, the buffer's radiance x 4096 summed, the lit picture's x 4096, the per-pixel ratio x 1024 and its square x 256)
                   kOutcomeAt = 16, kCntWords = 48;
/// Where a flat-lit hit's colour came from (the hit branch's numbers): the counters' words kCntSrc + n
constexpr uint32_t kSrcNone = 0, kSrcExact = 1, kSrcApprox = 2, kSrcTexture = 3, kSrcCard = 4, kSrcGround = 5, kSrcUnused = 6, kSrcOff = 7;
/// Whether this frame is a sampled one: the first frame the buffer is made for, then every kSampleEvery
inline bool sampled(uint64_t now, uint64_t last_sample) { return !last_sample || now % kSampleEvery == 0; }

/// The counters' buffer holds kSlotAt + kSlots words: the counters' words, then the lookups' fragments by the program's slot (1..kSlots - 1, assigned in order on a sampled frame)
constexpr uint32_t kSlots = 128, kSlotAt = 128, kCounterWords = kSlotAt + kSlots;
struct Counts {
    uint32_t w[kCntWords]{};
    uint32_t slot[kSlots]{};
};
/// How many fragments of a sampled frame had a lookup that stored an outcome (every outcome but none)
inline uint64_t fragments(const Counts& c) {
    uint64_t n = 0;
    for (uint32_t i = 1; i < kOutcomes; i++) n += c.w[kOutcomeAt + i];
    return n;
}

/// `vk: rt refl buffer: lookup fragments by program on the sampled frame: <key> <n> [water], ...`: the five programs whose lit draws had the most (keys by slot, slot 1 is keys[0])
inline std::string programs_line(const std::vector<uint64_t>& keys, const Counts& c, uint32_t top = 5) {
    std::vector<uint32_t> order;
    for (uint32_t i = 0; i < keys.size() && i + 1 < kSlots; i++)
        if (c.slot[i + 1]) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return c.slot[a + 1] > c.slot[b + 1]; });
    std::string s = "vk: rt refl buffer: lookup fragments by program on the sampled frame:";
    char t[96];
    for (uint32_t i = 0; i < order.size() && i < top; i++) {
        std::snprintf(t, sizeof t, "%s %016llx %u%s", i ? "," : "", static_cast<unsigned long long>(keys[order[i]]), c.slot[order[i] + 1], is_water(keys[order[i]]) ? " (water)" : "");
        s += t;
    }
    if (order.empty()) s += " none";
    return s;
}

/// What a frame's draws were (counted on the recording thread: the lit draws of programs the buffer way patched)
struct Draws {
    uint32_t opaque = 0, opaque_depth_write = 0, blended = 0, water = 0, other_target = 0;
    uint32_t mode_covered = 0, water_kind = 0, blended_left = 0;   // (ours: lit draws left out of the requests because the path-traced mode lights their pixels (guided, opaque): its own specular ray is theirs; the draws of the water's kind by the rule)
};

/// `vk: rt refl buffer: way buffer, trace <full|half> (<w>x<h>); draws a frame: ...; sampled frame <n>: ...`
inline std::string status_line(Size size, uint32_t width, uint32_t height, const Draws& d, uint64_t sample_frame, uint64_t pixels, const Counts& c, bool traced, float vector_deg, bool hit = false, int estimator = 0) {
    char buf[1400];
    const auto o = [&](uint32_t k) { return static_cast<unsigned long long>(c.w[kOutcomeAt + k]); };
    std::snprintf(buf, sizeof buf,
                  "vk: rt refl buffer: way buffer, buffer at %s size (%ux%u), vector tolerance %.1f degrees; lit draws a frame: %u opaque, %u opaque with depth write, %u blended, %u of the water programs, "
                  "%u into other targets; sampled frame %llu: %llu requests in %llu pixels (%u material F0, %u blended, %u by the water programs, %u from draws that write depth), each with its own fragment depth; "
                  "the pass %s; lookups %llu: %llu took the buffer's answer (%llu of them found nothing), %llu gate (roughness past its limit), %llu no buffer, %llu off screen, %llu no request last frame, "
                  "%llu depth disagreed, %llu vector disagreed, %llu not on the surface's plane; of the taken, %llu from a neighbouring texel's request",
                  size_name(size), width, height, static_cast<double>(vector_deg), d.opaque, d.opaque_depth_write, d.blended, d.water, d.other_target, static_cast<unsigned long long>(sample_frame),
                  static_cast<unsigned long long>(c.w[kCntRequests]), static_cast<unsigned long long>(pixels), c.w[kCntMetal], c.w[kCntBlended], c.w[kCntWater], c.w[kCntDepthWrite],
                  traced ? "traced" : "counted the requests only",
                  static_cast<unsigned long long>(fragments(c)), o(kOutTook) + o(kOutMiss) + o(kOutSearched), o(kOutMiss), o(kOutGate), o(kOutNoBuffer), o(kOutOffScreen), o(kOutNoRequest),
                  o(kOutDepth), o(kOutVector), o(kOutPlane), o(kOutSearched));
    std::string s = buf;
    if (traced) {
        std::snprintf(buf, sizeof buf, "; %u ray queries, %u requests took a neighbour's answer, %u found nothing", c.w[kCntRays], c.w[kCntTaken], c.w[kCntMissed]);
        s += buf;
    }
    if (traced && hit) {
        std::snprintf(buf, sizeof buf,
                      "; hits lit flat by where their colour came from: %u residual exact, %u approximate, %u the one texture, %u mesh card, %u ground, %u record unusable, %u no record (the instance's mean albedo), %u switched off; "
                      "grid lights: %u hits took the light walk, %u lights looked at, %u of them under the floor, %u shadow rays, %u hits with a light that reaches them",
                      c.w[kCntSrc + kSrcExact], c.w[kCntSrc + kSrcApprox], c.w[kCntSrc + kSrcTexture], c.w[kCntSrc + kSrcCard], c.w[kCntSrc + kSrcGround], c.w[kCntSrc + kSrcUnused], c.w[kCntSrc + kSrcNone],
                      c.w[kCntSrc + kSrcOff], c.w[kCntLightHits2], c.w[kCntLightWalked], c.w[kCntLightFloored], c.w[kCntLightRays], c.w[kCntLightHits]);
        s += buf;
        if (c.w[kCntWeight] > 0) {   // (ours: what the program that took the reflection makes of it, on the pixels that hold a request)
            const double n = c.w[kCntWeight], lb = c.w[kCntWeight + 1] / 4096.0 / n, ls = c.w[kCntWeight + 2] / 4096.0 / n, r = c.w[kCntWeight + 3] / 1024.0 / n, r2 = c.w[kCntWeight + 4] / 256.0 / n;
            std::snprintf(buf, sizeof buf, "; what the surfaces make of the reflection (%u requests' pixels at the end of the frame): the buffer's radiance %.4f, the lit picture there %.4f, the picture over the radiance %.3f per pixel +- %.3f (its Fresnel, its base colour and the lookup's weight: the game's own cube reflection goes through the same factor)", c.w[kCntWeight], lb, ls, r, std::sqrt(std::max(r2 - r * r, 0.0)));
            s += buf;
        }
        if (estimator == 2) {   // (ours: the hits' lights are the path-traced mode's own: the emissive list through its sampler, one shadow ray a hit)
            std::snprintf(buf, sizeof buf,
                          "; the hits' lights: the mode's own estimator (emissive sampling): %u hits drew, %u candidates with triangles, %u hits kept a light (%u shadow rays, %u reached the point), %u window candidates left out, %u own emissions added, light added %.4f a hit on average",
                          c.w[kCntEm], c.w[kCntEm + 1], c.w[kCntEm + 2], c.w[kCntEm + 3], c.w[kCntEm + 4], c.w[kCntEm + 5], c.w[kCntEm + 6],
                          c.w[kCntEm] ? static_cast<double>(c.w[kCntEm + 7]) / 1024.0 / static_cast<double>(c.w[kCntEm]) : 0.0);
            s += buf;
        } else {
            s += estimator == 1 ? "; the hits' lights: the grid's heaviest lights (the lantern pass's estimator)" : "; the hits' lights: none";
        }
    }
    return s;
}

}  // namespace mkwvk::rt_refl_buf
