/* The ray-traced ambient occlusion's rules (vk_rt.cpp), as plain functions: its switches' values, the frame ring its
   buffers live in, how the geometry extraction splits a draw's records among workgroups, and the R11G11B10 float packing the
   AO pass writes the scene through. No Vulkan: tests/test_rt.cpp checks them. */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace mkwvk::rt_policy {

/// The buffers alternate over this many frames: the replay keeps that many in flight (vk_replay.cpp's Frame ring)
constexpr int kSlots = 3;
inline int slot(uint64_t frame) { return (int)(frame % kSlots); }

/// Triangles a workgroup of the extraction shader takes at a time (shaders/rt_extract.comp: 256 threads, a triangle each)
constexpr uint32_t kTrianglesPerGroup = 256;
/// Workgroups to dispatch for a draw whose triangle count is only known on the GPU: enough that most draws take one pass,
/// bounded so the dispatch is cheap for the many small draws
inline uint32_t extraction_groups(uint32_t most_triangles) {
    const uint32_t g = (most_triangles + kTrianglesPerGroup - 1) / kTrianglesPerGroup;
    return g < 1 ? 1 : g > 64 ? 64 : g;
}

/// The switches: RX_VK_RTAO_RADIUS (1.5 world units), RX_VK_RTAO_STRENGTH (1, 0 to 1), RX_VK_RTAO_BIAS (0.02),
/// RX_VK_RTAO_TRIANGLES (the frame's capacity, 1048576), RX_VK_RTAO_DEBUG (0; 1 the AO alone, 2 the normals, +4 the
/// picture's y not flipped, +8 reversed depth, +16 the write path checked: the depth as grey, then a magenta clear, +32 no
/// rays traced)
struct Settings {
    float radius = 1.5f, strength = 1.0f, bias = 0.02f;
    uint32_t triangles = 1048576;
    int debug = 0;
};
inline int clamp_int(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
inline float clamp_float(float v, float lo, float hi) { return !(v == v) ? lo : v < lo ? lo : v > hi ? hi : v; }
inline Settings settings_from(const char* radius, const char* strength, const char* bias, const char* triangles, const char* debug) {
    Settings s;
    if (radius && *radius) s.radius = clamp_float((float)atof(radius), 0.05f, 1000.0f);
    if (strength && *strength) s.strength = clamp_float((float)atof(strength), 0.0f, 1.0f);
    if (bias && *bias) s.bias = clamp_float((float)atof(bias), 0.0f, 10.0f);
    if (triangles && *triangles) s.triangles = (uint32_t)clamp_int(atoi(triangles), 1024, 1 << 22);
    if (debug && *debug) s.debug = clamp_int(atoi(debug), 0, 63);
    return s;
}

/// The opt-in. The menu's Ray traced AO row (longshot_options.ini's ray_traced_ao: 0 Off, the default, then 1 Low, 2 Medium,
/// 3 High, 4 Ultra) says whether the game runs with it and at which step; RX_VK_RTAO, when set, says on or off for one run
/// over the row (on: at the row's step, or Medium when the row is Off). 0: off, nothing of ray tracing is asked of the
/// device and the game's own occlusion is untouched; else the step
inline int option_step(const char* env, int row) {
    const int step = row < 0 ? 0 : row > 4 ? 4 : row;
    if (env && *env) return atoi(env) > 0 ? (step ? step : 2) : 0;
    return step;
}

/// Ray-traced sun shadows with the occlusion (they share its structure and its rays' pass): the menu's Ray traced shadows row
/// (longshot_options.ini's ray_traced_shadows: 0 Off, the default, 1 On), or RX_VK_RT_SHADOWS for one run over it
inline bool shadows_from(const char* env, int row) { return env && *env ? atoi(env) > 0 : row > 0; }
/// RX_VK_RT_SHADOWS_SOFT (1 degree, 0 to 10: half the angle the sun's disc is seen under, which softens a shadow's edge the
/// more the farther its caster), RX_VK_RT_SHADOWS_REACH (300 world units a ray toward the sun looks, 1 to 100000),
/// RX_VK_RT_SHADOWS_BIAS (0.03), RX_VK_RT_SHADOWS_STRENGTH (1, 0 to 1), RX_VK_RT_SHADOWS_CHANNEL (1: the channel of the
/// game's shadow mask that is the sun's)
struct Sun {
    float tangent = 0.01745506f;   // (tan of 1 degree)
    float reach = 300.0f, bias = 0.03f, strength = 1.0f;
    int channel = 1;
};
inline Sun sun_from(const char* soft, const char* reach, const char* bias, const char* strength, const char* channel) {
    Sun s;
    if (soft && *soft) s.tangent = std::tan(clamp_float((float)atof(soft), 0.0f, 10.0f) * 0.01745329252f);
    if (reach && *reach) s.reach = clamp_float((float)atof(reach), 1.0f, 100000.0f);
    if (bias && *bias) s.bias = clamp_float((float)atof(bias), 0.0f, 10.0f);
    if (strength && *strength) s.strength = clamp_float((float)atof(strength), 0.0f, 1.0f);
    if (channel && *channel) s.channel = clamp_int(atoi(channel), 0, 3);
    return s;
}

/// Ray-traced lamp shadows (RX_VK_RT_LAMPS=1, with the occlusion: they share its structure). The game lights a place with a
/// list of lamps, its lanterns and braziers and the fairy's glow, and draws a shadow map for none of them: only the sun and
/// the moon cast shadows of the game's own. All the lamps' light at a pixel is multiplied by one channel of the game's
/// shadow mask (the third: written as all shadow, the lamps' light is gone), which the game leaves lit. So a ray goes from
/// each pixel toward each lamp near it, and what the lamps that are hidden would have lit is taken out of that channel
/// (shaders/rt_lamp.comp, then rt_shadow_mask.comp before the game's blur of the mask). RX_VK_RT_LAMPS_FAIRY (0; 1: the
/// fairy's glow casts shadows too: it moves all the time, and its shadows with it, which takes the eye off the scene),
/// RX_VK_RT_LAMPS_REACH (3: how far a lamp's shadows reach, in multiples of the range its record gives, lamp_of;
/// kLampLeast units at least and kLampFar at most), RX_VK_RT_LAMPS_HOUSING (0.6: a ray stops that far short of the
/// lamp at least, whose own housing is around it; kLampHousing of the lamp's range if that is more), RX_VK_RT_LAMPS_CHECK
/// (a count of frames: off and on in turns, for one run's screenshots of a still view), RX_VK_RT_LAMPS_CHANNEL (2)
struct LampSet {
    bool on = false, fairy = false;
    int check = 0, channel = 2;
    float reach = 3.0f, housing = 0.6f;
};
inline LampSet lampset_from(const char* on, const char* fairy, const char* check, const char* reach, const char* housing, const char* channel) {
    LampSet l;
    l.on = on && *on && atoi(on) > 0;
    if (fairy && *fairy) l.fairy = atoi(fairy) != 0;
    if (check && *check) l.check = clamp_int(atoi(check), 0, 100000);
    if (reach && *reach) l.reach = clamp_float((float)atof(reach), 0.25f, 10.0f);
    if (housing && *housing) l.housing = clamp_float((float)atof(housing), 0.0f, 10.0f);
    if (channel && *channel) l.channel = clamp_int(atoi(channel), 0, 3);
    return l;
}
inline bool lamps_now(const LampSet& l, uint64_t now) { return l.on && (l.check <= 0 || ((now / (uint64_t)l.check) & 1) != 0); }
/// The game's list of lamps: a storage block every lit draw is given (the vertex stage's first), 16 bytes of header, then
/// records of 96 bytes, 48 more bytes after the last. The header's first word counts the records in use (lamps first,
/// then records of other kinds), its third their capacity. A lamp's record, in 4-byte words: 0 a number (100: the
/// fairy's), 4 to 6 its colour, 7 one over its range, 8 to 10 where it is, 16 to 18 where it points, 19 its kind (0 all
/// round, 2 one that points). Found by their places: each lamp's falls on its lantern in the picture, the fairy's on
/// the fairy.
/// Its range was measured from the game's own list (2026-11-13, a street by day, the camera turned right round, 1318
/// frames): the list follows the view, and a lamp is in it only while a sphere of one over word 7 around the lamp
/// reaches into the view (lanterns: in the list up to 6.3 units outside the view's side planes and never beyond, one
/// over word 7 being 5.6 to 5.9 as their flames flicker; brighter lamps 8.4 against 8.2 and 10.2 against 10.0; a
/// brazier's fire 0.93 to 0.97 against 0.93; an effect's glow 0.0 against 0.2). For a lantern that is where its
/// colour over the distance squared has come down to kLampFaint; a fire's or an effect's colour is far brighter than
/// its small range, so the brightness is taken from the range (kLampFaint times its square), never from the colour:
/// counted from the colour, an effect's glow 40 units off outweighed every lantern, and its coming into the list and
/// leaving it as the camera turned flickered their light (Jay's recording).
/// The mask's channel holds more than these lamps' own light, though: lit only within a lantern's range of a lamp,
/// the night square is a seventh darker than all lit, within twice the range a sixtieth, within three times the
/// same; and a room's lanterns can be missing from the list altogether (the shooting gallery's), their light there
/// all the same. So a place's lamp light is in good part put there some other way, around the same lamps, and a
/// lamp's shadows are taken to reach three times its range, kLampLeast units at least (a fire's range is under a
/// unit, its light in the room is not).
/// A lamp that points lights the whole side it points to: with the mask's channel lit only inside the cone its
/// record seems to give (words 11 and 15, 10 and 25 degrees for a lantern) the picture loses nearly all the lamps'
/// light, and lit only outside it, none (the night square and the street, in turns of 40 frames)
constexpr uint32_t kLampHeadBytes = 16, kLampWords = 24, kLampTailBytes = 48, kLampsRead = 256, kLampsMost = 16, kFairyNumber = 100;
constexpr float kLampFaint = 0.3f;   // (a lamp's brightness over the distance squared at the end of its range)
constexpr float kLampFar = 40.0f;    // (no lamp's shadows are followed farther than this, whatever its range)
constexpr float kLampLeast = 12.0f;  // (and every lamp's this far: a fire's light fills its room, whatever its record's range)
constexpr float kLampSmall = 0.5f;   // (a range under this is an effect's glow, not a lamp: it casts no shadow)
constexpr float kLampFadeFrames = 30.0f;   // (a lamp's shadows come and go over this many frames: lamps_follow)
constexpr float kLampOutOfView = 0.8f;     // (of its range outside the view: the game may have dropped it for that alone)
constexpr float kLampForget = 80.0f;       // (an unlisted lamp this far past its reach from the eye is forgotten)
constexpr size_t kLampsKept = 64;          // (lamps followed at most)
// A ray stops this share of the lamp's range short of it. The game's lamps cast no shadows of the game's own, so
// nothing kept their makers from putting one inside its fitting or up among the beams: the shooting gallery's (ranges
// of 7 and 10 units) are hidden from most of their room by what is within 1.5 units of them, and from little of it
// by what is farther than 3 (the room all but dark with rays stopping 0.6, 1.5 and 0.3 of the range short, lit with 3)
constexpr float kLampHousing = 0.45f;
constexpr int kLampBlock = 0;   // (the vertex stage's storage binding)
/// The records to read of a block that is the list (its header's four words, its size): 0 when it is not
inline uint32_t lamp_records(const uint32_t head[4], uint64_t bytes) {
    const uint64_t record = kLampWords * 4, fixed = kLampHeadBytes + kLampTailBytes;
    if (bytes < fixed + record || (bytes - fixed) % record != 0) return 0;
    const uint64_t capacity = (bytes - fixed) / record;
    if (head[2] != capacity || head[0] > capacity) return 0;
    return head[0] < kLampsRead ? head[0] : kLampsRead;
}
struct Lamp {
    float place[3], reach;    // where it is, and how far its shadows reach
    float range = 0.0f;       // the range its record gives it (the game lists it while this reaches into the view)
    float way[3], sided;      // where it points, and 1 when it lights that side only (0: it shines all round)
    float bright, housing;    // its brightness; how far short of it a ray stops
    float strength = 1.0f;    // how much of its shadows' depth there is (lamps_follow: under 1 while it comes or goes)
    uint32_t number;
};
/// A record that is a lamp's (the records after the lamps hold other things: no colour, no kind of light), and one
/// whose range is a lamp's (an effect's glow is not)
inline bool lamp_of(const uint32_t* w, const LampSet& set, Lamp& out) {
    float f[kLampWords];
    __builtin_memcpy(f, w, sizeof f);
    for (int i : {4, 5, 6, 7, 8, 9, 10, 16, 17, 18, 19})
        if (!std::isfinite(f[i])) return false;
    if (f[4] < 0.0f || f[5] < 0.0f || f[6] < 0.0f || !(f[4] + f[5] + f[6] > 1e-3f) || f[4] + f[5] + f[6] > 3e4f) return false;
    if (!(f[7] > 1e-3f) || f[7] > 1e3f) return false;
    if (std::fabs(f[8]) > 1e6f || std::fabs(f[9]) > 1e6f || std::fabs(f[10]) > 1e6f) return false;
    const float turn = std::sqrt(f[16] * f[16] + f[17] * f[17] + f[18] * f[18]);
    const bool pointed = f[19] == 2.0f, all_round = f[19] == 0.0f;
    if (pointed ? !(turn > 0.9f && turn < 1.1f) : !(all_round && turn == 0.0f)) return false;
    if (w[0] == kFairyNumber && !set.fairy) return false;
    const float range = 1.0f / f[7];
    if (range < kLampSmall) return false;
    // (the fairy's glow is all its own light: its shadows end with its range)
    const float reach = w[0] == kFairyNumber ? range : clamp_float(range * set.reach, kLampLeast, kLampFar);
    // (the fairy has no fitting; a lamp's is taken to grow with its range)
    const float housing = w[0] == kFairyNumber ? set.housing * 0.5f : set.housing > kLampHousing * range ? set.housing : kLampHousing * range;
    for (int i = 0; i < 3; i++) out.place[i] = f[8 + i], out.way[i] = pointed ? f[16 + i] / turn : 0.0f;
    out.reach = reach, out.range = range, out.sided = pointed ? 1.0f : 0.0f;
    out.bright = kLampFaint * range * range, out.housing = housing, out.strength = 1.0f, out.number = w[0];
    return true;
}
/// How far outside the view's four side planes a place is (under 0: inside them all), through the camera's
/// view-projection (row major). A place behind the eye is outside. With no camera (all zeros): far inside
inline float view_outside(const float vp[16], const float p[3]) {
    float worst = -1e30f;
    for (int row = 0; row < 2; row++)
        for (int sign = -1; sign <= 1; sign += 2) {
            float plane[4];
            for (int i = 0; i < 4; i++) plane[i] = vp[12 + i] + (float)sign * vp[row * 4 + i];
            const float len = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
            if (!(len > 1e-12f)) continue;
            const float out = -(plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] + plane[3]) / len;
            if (out > worst) worst = out;
        }
    return worst;
}
/// The lamps whose shadows are cast, from the frame's list. The game drops a lamp from its list once nothing in view
/// is within the lamp's own range (lamp_of), while its shadows reach farther: cast from the list alone, a torch's
/// shadows went when the camera turned from the torch and came back with it (Jay, the Deku Tree's basement). So a lamp
/// once listed is kept: while it is out of the list and its range is out of the view, it is taken to be burning as it
/// was. Out of the list with its range in the view, it has gone out (or the game has no use for it there): its
/// shadows' depth goes down over kLampFadeFrames frames, then it is forgotten; a lamp new to the list comes up over as
/// many. The fairy is never kept unlisted (she moves), nor a lamp far from the eye. `frames` since the lamps were last
/// followed; after a gap (a load, a menu: another place may have other lamps at the same spots) the list is taken as it
/// is. A lamp is the same one by its number and its place (the fairy by her number)
inline void lamps_follow(std::vector<Lamp>& kept, const std::vector<Lamp>& listed, uint64_t frames, const float vp[16], const float eye[3]) {
    if (frames > (uint64_t)kLampFadeFrames) {
        kept = listed;
        return;
    }
    const float step = (float)frames / kLampFadeFrames;
    std::vector<bool> taken(listed.size(), false);
    std::vector<bool> still;   // (each kept lamp: in the list this frame)
    for (size_t k = 0; k < kept.size();) {
        size_t found = listed.size();
        for (size_t i = 0; i < listed.size() && found == listed.size(); i++) {
            if (taken[i] || listed[i].number != kept[k].number) continue;
            const float dx = listed[i].place[0] - kept[k].place[0], dy = listed[i].place[1] - kept[k].place[1], dz = listed[i].place[2] - kept[k].place[2];
            if (listed[i].number == kFairyNumber || dx * dx + dy * dy + dz * dz < 0.25f) found = i;
        }
        const float before = kept[k].strength;
        if (found < listed.size()) {
            taken[found] = true, kept[k] = listed[found];
            kept[k].strength = before + step < 1.0f ? before + step : 1.0f;
            still.push_back(true), k++;
            continue;
        }
        const float ex = kept[k].place[0] - eye[0], ey = kept[k].place[1] - eye[1], ez = kept[k].place[2] - eye[2];
        const bool far_off = std::sqrt(ex * ex + ey * ey + ez * ez) > kept[k].reach + kLampForget;
        const bool out_of_view = kept[k].number != kFairyNumber && view_outside(vp, kept[k].place) > kLampOutOfView * kept[k].range;
        if (!far_off && out_of_view) {
            still.push_back(false), k++;   // (as it was)
        } else if (!far_off && before - step > 0.0f) {
            kept[k].strength = before - step;
            still.push_back(false), k++;
        } else {
            kept.erase(kept.begin() + (long)k);
        }
    }
    // (never more than kLampsKept: the unlisted ones make room, the longest kept first)
    size_t coming = 0;
    for (size_t i = 0; i < listed.size(); i++) coming += taken[i] ? 0 : 1;
    for (size_t k = 0; k < kept.size() && kept.size() + coming > kLampsKept;) {
        if (still[k]) k++;
        else kept.erase(kept.begin() + (long)k), still.erase(still.begin() + (long)k);
    }
    for (size_t i = 0; i < listed.size(); i++)
        if (!taken[i]) {
            kept.push_back(listed[i]);
            kept.back().strength = step < 1.0f ? step : 1.0f;
        }
}
/// The lamps nearest the eye, as shaders/rt_lamp.comp's block has them (three vec4 each): the count, kLampsMost at most.
/// One farther than its reach and 60 units more lights nothing in view
inline uint32_t nearest_lamps(const std::vector<Lamp>& all, const float eye[3], float out[][12], uint32_t most) {
    std::vector<std::pair<float, uint32_t>> by;
    for (uint32_t i = 0; i < all.size(); i++) {
        const float dx = all[i].place[0] - eye[0], dy = all[i].place[1] - eye[1], dz = all[i].place[2] - eye[2];
        const float away = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (away <= all[i].reach + 60.0f) by.emplace_back(away, i);
    }
    std::sort(by.begin(), by.end());
    uint32_t n = 0;
    for (; n < by.size() && n < most; n++) {
        const Lamp& l = all[by[n].second];
        const float v[12] = {l.place[0], l.place[1], l.place[2], l.reach, l.way[0], l.way[1], l.way[2], l.sided, l.bright, l.housing, l.strength, 0.0f};
        __builtin_memcpy(out[n], v, sizeof v);
    }
    return n;
}

/// Where the sun's light goes, from the camera block a shadow map is drawn through (rt_probe_policy.h camera_block's
/// layout: the projection at 0x70, the view-projection at 0x30, row major). The sun's maps are drawn through an
/// orthographic camera (a lamp's through a perspective one): its projection's last row is (0, 0, 0, 1) and its third
/// (0, 0, a, b), and the depth grows along the view-projection's third row, the way the light travels. False for any
/// other block
inline bool light_direction(const float* c, float direction[3]) {
    const float* p = c + 0x70 / 4;
    const float* vp = c + 0x30 / 4;
    if (p[12] != 0.0f || p[13] != 0.0f || p[14] != 0.0f || p[15] != 1.0f || p[8] != 0.0f || p[9] != 0.0f || !(p[10] != 0.0f)) return false;
    if (vp[12] != 0.0f || vp[13] != 0.0f || vp[14] != 0.0f || vp[15] != 1.0f) return false;
    const float len = std::sqrt(vp[8] * vp[8] + vp[9] * vp[9] + vp[10] * vp[10]);
    if (!(len > 1e-12f) || !std::isfinite(len)) return false;
    for (int i = 0; i < 3; i++) direction[i] = vp[8 + i] / len;
    return true;
}
/// Two shadow maps are one light's: their directions are the same within a fraction of a degree
inline bool same_light(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] > 0.9999f; }
/// The sun among the frame's lights whose shadow maps are drawn through such a camera: the one with the most maps (its
/// cascades and the maps of single things are many targets; another such light, a wide map of the whole place, is one),
/// then the one with the most draws
inline bool more_sun(uint32_t targets, uint32_t draws, uint32_t than_targets, uint32_t than_draws) {
    return targets != than_targets ? targets > than_targets : draws > than_draws;
}
/// The sun's direction of an earlier frame still serves: its maps are not all drawn every frame (found: the frame, ~0 never)
inline bool sun_known(uint64_t found, uint64_t now) { return found != ~0ull && now >= found && now - found <= 30; }

/// RX_VK_RT_BLANK=<format>:<width>x<height>x<layers>[=<value>]: a look at what the lit passes take their light from. The
/// texture of that Vulkan format number and size (its layers, or its depth) that a lit draw samples is cleared to the value
/// (0 without one) before the frame's first lit draw, every frame: what goes dark with it was its light. For finding the
/// game's ambient light, with the sun's channel written as all shadow (RX_VK_RT_SHADOWS_CHECK=2)
struct Blank {
    int format = 0;   // 0: none asked
    uint32_t width = 0, height = 0, layers = 0;
    float value = 0.0f;
};
inline Blank blank_from(const char* v) {
    Blank b;
    if (!v || !*v) return b;
    char* end = nullptr;
    const long format = strtol(v, &end, 10);
    if (format <= 0 || *end != ':') return b;
    const long w = strtol(end + 1, &end, 10);
    if (w <= 0 || *end != 'x') return b;
    const long h = strtol(end + 1, &end, 10);
    if (h <= 0 || *end != 'x') return b;
    const long l = strtol(end + 1, &end, 10);
    if (l <= 0 || (*end && *end != '=')) return b;
    b.format = (int)format, b.width = (uint32_t)w, b.height = (uint32_t)h, b.layers = (uint32_t)l;
    if (*end == '=') b.value = clamp_float((float)atof(end + 1), 0.0f, 65504.0f);
    return b;
}
inline bool blank_is(const Blank& b, int format, uint32_t width, uint32_t height, uint32_t depth, uint32_t layers) {
    return b.format && b.format == format && b.width == width && b.height == height && (b.layers == layers || b.layers == depth);
}

/// Ray-traced bounce light, with the occlusion (it shares its structure and its rays' pass): the
/// menu's Ray traced GI row (longshot_options.ini's ray_traced_gi: 0 Off, the default, 1 On), or RX_VK_RTGI for one run over it.
/// Light that left a lit surface reaches the ones near it, in that surface's colour; the game's own lighting has none of
/// it. One more ray a pixel finds the nearest surface and takes its light from the last frame's lit picture, blended over
/// the frames and smoothed, and the result is added to the lit scene times what each surface reflects. RX_VK_RTGI_GAIN
/// (kGain, 0 to 8: how much of it is added; 0 traces it and adds none), RX_VK_RTGI_REACH (40 world units a bounce ray looks,
/// 1 to 1000), RX_VK_RTGI_MOST (6, 0.1 to 1000: the most a surface's light counts for, in what a sunlit surface of the
/// middle reflectance looks like, so one bright spot does not flicker through the bounce), RX_VK_RTGI_UNSEEN (1, 0 to
/// 1: the share of a sunlit surface's look that one outside the picture is given; 0: such a surface sends no light),
/// RX_VK_RTGI_HISTORY (32 frames blended, 1 to 64), RX_VK_RTGI_VIEW (1: the bounce alone in place of the scene),
/// RX_VK_RTGI_CHECK (0; a count of frames: none of it is added for that many frames, then all of it for as many, in
/// turns, so one run's screenshots of a still view show what it adds), RX_VK_RTGI_INDOOR (kIndoor, 0 to 16: the gain
/// is that many times itself in an enclosed place, and between 1 and that as the place is found to be more enclosed:
/// enclosed_of below. A dark hall's surfaces send little light on, and the bounce there is slight: 1 leaves it so.
/// The two were 1 and 4 at first; in play a room's bounce was found overwhelming at 4, and the whole of it a little
/// much out of doors),
/// RX_VK_RTGI_SCALE (2: the bounce's pictures are half the scene's size each way, whatever the occlusion's are; 1: the
/// occlusion's size, which is the scene's on the High and Ultra steps. Bounce light changes slowly over a surface, and a
/// ray for each pixel of the half-size picture costs about half of what one for each scene pixel does: bounce_scale),
/// RX_VK_RTGI_TINT (kTint, 0 to 1: how far a surface's own colour is taken against what the place's surfaces look
/// like. The game draws forward and a surface's colour is not to be had: it is taken from the lit pixel, whose colour is
/// the light's times the surface's. The bounce's light has the light's colour in it already, so in a place lit in a
/// colour, a room by candles, that colour was in the sum twice, and a room papered red went red all over. At 1 the
/// pixel's colour is divided by the mean colour of the place's pixels, for each unit of brightness: a surface of the
/// place's mean colour reflects all colours alike and the bounce leaves the place's colour as it is; at 0 the lit
/// pixel's colour is the surface's, as it was. Neither is right, the place's mean being its light's colour times its
/// surfaces' mean; 1 errs toward no colour of the bounce's own, and is what was measured to leave a red room its
/// colour, red to green 2.48 against the room's 2.42 and 3.13 at 0, and a town square as it was:
/// docs/tested, the ray-tracing run29)
// (the strengths were chosen in play with settings side by side: 0.85 and twice that indoors on Hookshot's build, then
// 0.9 against 0.85 on this one, the more noticeable of the two; then 1.0, between 0.9 and 1.1, once the guess for what
// is outside the picture counted for kUnseen of what it did, which took some of the bounce's lift of a picture with it)
constexpr float kGain = 1.0f, kIndoor = 2.0f;
/// RX_VK_RTGI_REFLECTS (0.08 to 1): the most a surface is taken to reflect. What a surface reflects is not to be had
/// (the game draws forward): it is the middle reflectance times how much brighter the lit pixel is than the place's
/// surfaces look in the light it is in (shaders/rt_gi_apply.comp). That holds while the game lights everything in a
/// place alike. It lights its characters more than its walls, so a character in shade reads as the most reflective
/// thing there and took the most of the bounce: Link in an alley's shade beside sunlit ground looked lit from within
/// (his face 41% brighter than without the bounce, the walls beside him 16% to 27%). Lower, he is calmer, but not for
/// the right reason, and at a cost: at 0.4, the middle reflectance, every surface brighter than the place's mean takes
/// the same share, an even wash over a stone wall that took a third of its contrast. What lit him is the guess for what
/// a ray meets outside the picture (shaders/rt_ao.comp kGuessEdge), so this stays where it was
constexpr float kReflectsMost = 0.9f;
constexpr float kTint = 1.0f;
/// RX_VK_RTGI_UNSEEN (0 to 1): the share of the guess for a hit the last picture does not show (shaders/rt_ao.comp: the
/// sunlit look, where the structure has nothing between the hit and the sun). The structure holds what the frame draws,
/// so what would shade such a hit is often not in it and the guess is too bright; a thing near the eye sends most of
/// its rays out of the picture, and at 1 the player in shade took a sunlit street's light from every side (the bounce's
/// light at his place 1.84 times his surroundings', 1.25 with none of the guess). Chosen in play against 1 and 0.5
constexpr float kUnseen = 0.3f;
struct Bounce {
    bool on = false;
    float gain = kGain, reach = 40.0f, most = 6.0f, unseen = kUnseen, indoor = kIndoor;
    int history = 32, view = 0, check = 0;
    int scale = 2;   // scene pixels a pixel of its pictures stands for, each way, at least (RX_VK_RTGI_SCALE)
    float tint = kTint;   // how far a surface's colour is taken against the place's (RX_VK_RTGI_TINT)
    float reflects = kReflectsMost;   // the most a surface is taken to reflect (RX_VK_RTGI_REFLECTS)
};
/// The scene pixels a pixel of the bounce's pictures stands for, each way: what was asked, and never fewer than one of
/// the occlusion's does (its rays go from the occlusion's pixels: one in each `bounce_scale / occlusion's scale` each way)
inline int bounce_scale(const Bounce& b, int occlusion_scale) {
    const int least = occlusion_scale >= 2 ? 2 : 1;
    return b.scale > least ? b.scale : least;
}
/// RX_VK_RTGI_CHECK's turns: the frames the bounce is added in (every frame without the switch)
inline bool bounce_turn(int check, uint64_t now) { return check <= 0 || ((now / (uint64_t)check) & 1) != 0; }
inline Bounce bounce_from(const char* on, int row, const char* gain, const char* reach, const char* most, const char* unseen,
                          const char* history, const char* view, const char* check = nullptr, const char* indoor = nullptr,
                          const char* scale = nullptr, const char* tint = nullptr, const char* reflects = nullptr) {
    Bounce b;
    b.on = on && *on ? atoi(on) > 0 : row > 0;
    if (gain && *gain) b.gain = clamp_float((float)atof(gain), 0.0f, 8.0f);
    if (reach && *reach) b.reach = clamp_float((float)atof(reach), 1.0f, 1000.0f);
    if (most && *most) b.most = clamp_float((float)atof(most), 0.1f, 1000.0f);
    if (unseen && *unseen) b.unseen = clamp_float((float)atof(unseen), 0.0f, 1.0f);
    if (history && *history) b.history = clamp_int(atoi(history), 1, 64);
    if (view && *view) b.view = atoi(view) >= 2 ? 2 : atoi(view) > 0 ? 1 : 0;   // (2: what the rays found, rt_ao.comp)
    if (check && *check) b.check = clamp_int(atoi(check), 0, 100000);
    if (indoor && *indoor) b.indoor = clamp_float((float)atof(indoor), 0.0f, 16.0f);
    if (scale && *scale) b.scale = atoi(scale) >= 2 ? 2 : 1;
    if (tint && *tint) b.tint = clamp_float((float)atof(tint), 0.0f, 1.0f);
    if (reflects && *reflects) b.reflects = clamp_float((float)atof(reflects), 0.08f, 1.0f);
    return b;
}
/// The lit passes' lighting block (found by setting its floats in a bound copy: docs/tested, the ray-tracing run08): the
/// fragment stage's uniform buffer 3 (NVN's binding), 16,960 bytes, one buffer for every lit draw of a frame. In it the
/// sun's colour (three floats), the way its light goes (a unit vector) and a scale of the ambient light (one float). The
/// bounce reads the way the sun's light goes from it, where no shadow map says; nothing of it is written. (Its colours
/// are not the scene's: the scene's colour carries the exposure, and the market's sunlit ground is under 0.08 of the
/// sun's colour in it. An indoor place has them in larger numbers still: the shooting gallery's sun 32 times the
/// market's, the Temple of Time's 8 times)
constexpr int kLightingStage = 1, kLightingSlot = 3;
constexpr uint64_t kLightingBytes = 16960;
constexpr uint32_t kSunColourAt = 0x50, kSunWayAt = 0x170, kAmbientScaleAt = 0x440;
constexpr uint32_t kLightingHead = kAmbientScaleAt + 4;   // (the bytes of it that are read)
struct Lighting {
    float sun_colour[3]{}, sun_way[3]{};
    float ambient = 0.0f;
};
/// The first bytes of a buffer bound there are that block's: the sun's way is a unit vector (or none: a place without a
/// sun), its colour and the ambient scale are numbers a light can have. False for any other buffer of that size
inline bool lighting_block(const uint8_t* bytes, uint64_t n, Lighting& out) {
    if (!bytes || n < kLightingHead) return false;
    std::memcpy(out.sun_colour, bytes + kSunColourAt, 12);
    std::memcpy(out.sun_way, bytes + kSunWayAt, 12);
    std::memcpy(&out.ambient, bytes + kAmbientScaleAt, 4);
    float len = 0.0f;
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(out.sun_colour[i]) || out.sun_colour[i] < 0.0f || out.sun_colour[i] > 10000.0f) return false;
        if (!std::isfinite(out.sun_way[i])) return false;
        len += out.sun_way[i] * out.sun_way[i];
    }
    if (!(len == 0.0f || std::fabs(len - 1.0f) <= 2e-3f)) return false;
    return std::isfinite(out.ambient) && out.ambient >= 0.0f && out.ambient <= 64.0f;
}
/// The block of an earlier frame still serves (seen: the frame, ~0 never): a pause or another scene does not keep it
inline bool lighting_known(uint64_t seen, uint64_t now) { return seen != ~0ull && now >= seen && now - seen <= 30; }
/// What the lit scene's own pixels look like, counted by shaders/rt_gi_apply.comp and read back a few frames on: the
/// ones that face the sun with a free ray toward it (their colour for each unit they face it), and the others (their
/// brightness). They stand for a surface of the middle reflectance in the sun and out of it: a pixel's reflectance is
/// the middle one times how much brighter or darker it is than that, and a sunlit surface a bounce ray meets outside the
/// picture sends back what the sunlit ones in it look like. The structure holds what the frame draws, and the game draws
/// what is in view: indoors the ceiling is not in it, every ray toward the sun is free, and the "sunlit" pixels are the
/// dark floor, so that is what the unseen ones are taken for. (With the sun's own colour from the lighting block for
/// them, the Temple of Time's dark corridor went from near black to grey.) The counts: sunlit pixels, their red, green
/// and blue sums, shaded pixels, their brightness's sum, the pixels facing the sun at all, and the shaded pixels' red,
/// green and blue sums (their colour: Bounce::tint), the sums in kLooksScale to 1. A mean needs kLooksLeast pixels,
/// and a frame with fewer has no such look (the one before's is not kept: the shooting gallery, with no sunlit pixel,
/// ran with the title screen's); a reading moves it a tenth of the way, so one frame's odd count does not flicker through
/// the bounce
constexpr uint32_t kLooksLeast = 64;
constexpr float kLooksScale = 4096.0f;
struct Looks {
    float sunlit[3]{};
    float shade = 0.0f;
    float shade_colour[3]{};   // what the pixels out of the sun look like, in colour
    bool has_sunlit = false, has_shade = false;
    uint32_t n_sunlit = 0, n_shaded = 0, n_faced = 0;   // the last count's pixels: sunlit, shaded, and facing the sun at all
};
constexpr int kLooksWords = 10;
inline void looks_blend(Looks& l, const uint32_t c[kLooksWords]) {
    l.n_sunlit = c[0], l.n_shaded = c[4], l.n_faced = c[6];
    if (c[0] >= kLooksLeast) {
        for (int i = 0; i < 3; i++) {
            const float v = (float)((double)c[1 + i] / (double)kLooksScale / (double)c[0]);
            l.sunlit[i] = l.has_sunlit ? l.sunlit[i] + (v - l.sunlit[i]) * 0.1f : v;
        }
        l.has_sunlit = true;
    } else {
        l.has_sunlit = false;
    }
    if (c[4] >= kLooksLeast) {
        const float v = (float)((double)c[5] / (double)kLooksScale / (double)c[4]);
        for (int i = 0; i < 3; i++) {
            const float colour = (float)((double)c[7 + i] / (double)kLooksScale / (double)c[4]);
            l.shade_colour[i] = l.has_shade ? l.shade_colour[i] + (colour - l.shade_colour[i]) * 0.1f : colour;
        }
        l.shade = l.has_shade ? l.shade + (v - l.shade) * 0.1f : v;
        l.has_shade = true;
    } else {
        l.has_shade = false;
    }
}
inline float looks_brightness(const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
/// The most a surface's light counts for, in the scene's units: that many times what a sunlit surface looks like (a
/// shaded one where no sunlit one was counted), and no cap to speak of until something was
inline float bounce_cap(float most, const Looks& l) {
    const float sun = l.has_sunlit ? looks_brightness(l.sunlit) : 0.0f, shade = l.has_shade ? l.shade : 0.0f;
    const float look = sun > shade ? sun : shade;
    return look > 0.0f ? most * look : 1.0e4f;
}
/// How enclosed the place is, 0 to 1, from the same looks. Where the sun reaches, the pixels the rays have in the sun look
/// several times brighter than the others (the market and Kokiri Forest: 7 times). Where they look no brighter (the Temple
/// of Time's corridor: 1.3 times) nothing is lighting what the rays took for sunlit: the sun is shut out by what is not in
/// the structure, a ceiling. Open at kOpenTimes and over, enclosed at kEnclosedTimes and under, smoothly between. Under an
/// open sky the pixels out of the sun are bright too, and the sun's share is smaller than between a town's houses:
/// Hyrule Field by day is 2.3 to 3.3 times, by night under the moon 2.3 to 3.8, the temple's hall with its shafts of light
/// 1.8. (The bounds were 4 and 1.5 at first, from the market and the temple alone: the field then read 0.2 to 0.76
/// enclosed by day and 0.7 by night, and its bounce was two to three times itself.) What a reading says:
/// - no sun known: enclosed, lit by lamps;
/// - a fair share of the counted pixels sunlit (kSunlitShare): the ratio above;
/// - few sunlit, but a fair share facing the sun (kFacedShare): their rays are blocked, the place is shut in by what is
///   in view (the shooting gallery): enclosed;
/// - else nothing (negative): a view of walls turned from the sun, or nothing counted yet.
/// (Geometry alone cannot say: the ceiling out of view is not drawn. The sky's pixels cannot: there are none when the
/// ground is looked at)
constexpr float kOpenTimes = 2.2f, kEnclosedTimes = 1.5f;
constexpr uint32_t kSunlitShare = 100, kFacedShare = 20;   // (one in a hundred, one in twenty)
inline float enclosed_of(const Looks& l, bool sun_known) {
    if (!l.has_shade) return -1.0f;
    if (!sun_known) return 1.0f;
    const uint64_t all = (uint64_t)l.n_sunlit + l.n_shaded;
    if (l.has_sunlit && (uint64_t)l.n_sunlit * kSunlitShare >= all) {
        const float ratio = looks_brightness(l.sunlit) / (l.shade > 1e-6f ? l.shade : 1e-6f);
        const float t = clamp_float((kOpenTimes - ratio) / (kOpenTimes - kEnclosedTimes), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }
    if ((uint64_t)l.n_faced * kFacedShare >= all) return 1.0f;
    return -1.0f;
}
/// Over the frames, as a thing of the place and not of the view: in the Great Deku Tree the ratio went from 0.85 to 4.65
/// with what was in view, a lit floor or a dark wall, and a measure that followed it had the gain go from 1 to 4 and back
/// as the camera turned. The mean of the readings since a load (claims: how many said something), then no more than
/// kEnclosedRate of the way a frame: about eight seconds to follow at 60 frames a second
constexpr float kEnclosedRate = 0.002f;
inline float enclosed_blend(float enclosed, uint32_t& claims, const Looks& l, bool sun_known) {
    const float now = enclosed_of(l, sun_known);
    if (now < 0.0f) return enclosed;
    if (claims < 0xFFFFFFFFu) claims++;
    const float mean = 1.0f / (float)claims;
    return enclosed + (now - enclosed) * (mean > kEnclosedRate ? mean : kEnclosedRate);
}
/// The frame's gain: the gain asked for, times the indoor strength as far as the place is enclosed
inline float bounce_gain(float gain, float indoor, float enclosed) {
    return gain * (1.0f + clamp_float(enclosed, 0.0f, 1.0f) * (indoor - 1.0f));
}
/// The part of the gain that is in the scene the next frame's bounce rays read: 1 at most. A surface's bounce is light it
/// sends on in turn, and with more than its own share of it fed back an enclosed place would grow brighter every frame;
/// the rest is added after the scene is kept
inline float kept_gain(float gain) { return gain < 1.0f ? gain : 1.0f; }
/// The last frames can be blended with, and the last frame's lit picture read: the rays' pictures were written within the
/// last few frames (written: the frame, ~0 never) and are this size's (not made anew)
inline bool bounce_past(bool same_picture, uint64_t written, uint64_t now) {
    return same_picture && written != ~0ull && now >= written && now - written <= 8;
}
/// The bounce's smoothing: across and down, twice; how far apart the pixels of a pass are, and which way it goes
constexpr int kBounceSmoothings = 4;
inline void bounce_step(int pass, int32_t step[2]) {
    const int32_t apart = pass < 2 ? 1 : 3;
    step[0] = (pass & 1) == 0 ? apart : 0, step[1] = (pass & 1) == 0 ? 0 : apart;
}

/// What the rays cost, and how their noise is taken out: the occlusion's picture is the scene's size or half of it each way
/// (scale 1 or 2), each of its pixels traces that many rays a frame, and with the denoiser the frames are blended (history:
/// how many at most, so sixteen frames of two rays are thirty-two rays) and smoothed. The frame's triangles are captured and
/// its structure built every second frame (every: the frame between traces the one before's, so what moved since is
/// occluded where it was a frame ago; the world's own triangles are where they were, placed exactly). The build is the
/// largest part of what the rays' passes cost, 0.8 ms of a frame in a town square, and every second frame halves it; a
/// walk with looks around showed no flicker of one frame's period from it, and in play it was not seen
/// (docs/tested, the ray-tracing run04). RX_VK_RTAO_QUALITY names a step: low (half size, 1 ray), medium (half size, 2 rays:
/// the default), high (full size, 2 rays), ultra (full size, 4 rays), or 1 to 4. RX_VK_RTAO_RAYS (1 to 64),
/// RX_VK_RTAO_SCALE (1 or 2), RX_VK_RTAO_DENOISE (0: neither blended nor smoothed), RX_VK_RTAO_HISTORY (1 to 64 frames)
/// and RX_VK_RTAO_BUILD_EVERY (1 to 4 frames; 1: a build every frame) each change one thing of the step
struct Shape {
    int scale = 2, rays = 2;
    bool denoise = true;
    int history = 16;
    int every = 2;
};
inline Shape shape_from(const char* quality, const char* rays, const char* scale, const char* denoise, const char* history,
                        const char* every) {
    Shape s;
    if (quality && *quality) {
        const char c = (char)(quality[0] | 0x20);   // (the name's first letter in either case, or the number)
        if (c == 'l' || c == '1') s.scale = 2, s.rays = 1;
        else if (c == 'h' || c == '3') s.scale = 1, s.rays = 2;
        else if (c == 'u' || c == '4') s.scale = 1, s.rays = 4;
    }
    if (every && *every) s.every = clamp_int(atoi(every), 1, 4);
    if (rays && *rays) s.rays = clamp_int(atoi(rays), 1, 64);
    if (scale && *scale) s.scale = atoi(scale) >= 2 ? 2 : 1;
    if (denoise && *denoise) s.denoise = atoi(denoise) != 0;
    if (history && *history) s.history = clamp_int(atoi(history), 1, 64);
    return s;
}
/// A frame traces the structure an earlier frame built instead of capturing and building its own: one was built (built: its
/// frame, ~0 none), fewer than `every` frames ago
inline bool structure_reused(int every, uint64_t built, uint64_t now) {
    return every > 1 && built != ~0ull && now > built && now - built < (uint64_t)every;
}
/// The game's own ambient occlusion (found in a frame's dump): a compute program makes it of the half-size linear depth
/// into an R8 image, at the start of a frame from the frame before's depth; two more blur it; the lighting's draws read
/// the last of them into the shadow mask the lit passes take. This is that first program's key. With RX_VK_RTAO the
/// ray-traced occlusion is written into the image the lighting reads, and those programs are not run
constexpr uint64_t kGameAoProgram = 0x171c34b219c9c1a5ull;
/// The game's own occlusion is left out this frame: the ray-traced one was written into its image in the last two frames
/// (written: the frame, ~0 never). Until it was, and when it stops (another scene, a failure), the game makes its own again,
/// so the image the lighting reads always holds one of the two
inline bool game_ao_replaced(uint64_t written, uint64_t now) { return written != ~0ull && now >= written && now - written <= 2; }
/// The occlusion's picture for a scene of that size: every scene pixel has an occlusion pixel at or before it
inline uint32_t occlusion_size(uint32_t scene, int scale) { return scale <= 1 ? scene : (scene + (uint32_t)scale - 1) / (uint32_t)scale; }
/// The history is this view's: written within the last few frames (a frame or two without the pass keeps it, a pause or
/// another scene does not), for the same picture
inline bool history_usable(bool denoise, bool same_picture, uint64_t written, uint64_t now) {
    return denoise && same_picture && written != ~0ull && now >= written && now - written <= 8;
}

/// RX_VK_RTAO_REACH (1000 world units, 10 to 100000): a triangle with a corner farther than that from the eye is left out of
/// the structure. A frame draws things far outside the scene (a sky's dome, a backdrop), and one triangle a hundred thousand
/// units away makes the structure's bounds so wide that every ray visits most of it: the tracing took seconds, and the
/// device was lost
inline float reach_from(const char* v) { return v && *v ? clamp_float((float)atof(v), 10.0f, 100000.0f) : 1000.0f; }
/// The eye's place in the world from the inverted view-projection (row major, world = M * clip): a perspective camera's eye
/// is the clip point (0, 0, 1, 0), whatever the depth range. False when the matrix has no such point (an orthographic one)
inline bool eye_of(const float inv_vp[16], float eye[3]) {
    const float w = inv_vp[14];
    if (!(std::fabs(w) > 1e-20f)) return false;
    eye[0] = inv_vp[2] / w, eye[1] = inv_vp[6] / w, eye[2] = inv_vp[10] / w;
    return std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]);
}

/// The triangles a frame's structure is built over, where the device cannot build from a count of its own: the vertex draws'
/// parts of the capture (known as they are given out) and the mesh draws' triangles, which only the GPU counts. Their count
/// in the last frames read back (mesh_seen, 0xFFFFFFFF until one was) with half as many again and room for a few small
/// draws, so a scene that grows is whole again a few frames on; the capacity when none was read, and never more than it
inline uint32_t build_triangles(uint32_t capacity, uint32_t captured, uint32_t mesh_seen) {
    if (mesh_seen == 0xFFFFFFFFu) return capacity;
    const uint64_t n = (uint64_t)captured + mesh_seen + mesh_seen / 2 + 8192;
    return n > capacity ? capacity : (uint32_t)n;
}

/// RX_VK_RTAO_VERTEX (1): the vertex draws' triangles too, captured by transform feedback; 0 leaves the structure the mesh draws'
inline bool vertex_capture_from(const char* v) { return !(v && *v) || atoi(v) != 0; }

/// The vertex draws' triangles (vk_rt.cpp capture_begin). A vertex stage's SPIR-V, changed so that transform feedback captures
/// its position output: buffer 0, kCaptureBytes a vertex (the clip-space x, y, z, w as the stage leaves them). Vulkan takes the
/// capture from the module alone: the TransformFeedback capability, the entry point's Xfb execution mode, and the output's
/// XfbBuffer, XfbStride and Offset decorations. False, and the words as they were, for anything but a module with one vertex
/// entry point and one output variable decorated as the position (Eden's vertex stages have just that), or one that
/// captures already
constexpr uint32_t kCaptureBytes = 16;
inline bool capture_position(std::vector<uint32_t>& w) {
    constexpr uint32_t kOpEntryPoint = 15, kOpExecutionMode = 16, kOpCapability = 17, kOpVariable = 59, kOpDecorate = 71;
    constexpr uint32_t kOpMemberDecorate = 72;
    constexpr uint32_t kBuiltIn = 11, kOffset = 35, kXfbBuffer = 36, kXfbStride = 37, kXfb = 11, kTransformFeedback = 53;
    if (w.size() < 5 || w[0] != 0x07230203u) return false;
    size_t capabilities_end = 0, entry_end = 0, position_end = 0;
    uint32_t entry = 0, position = 0, storage = ~0u;
    int entries = 0;
    bool has_capability = false;
    for (size_t at = 5; at < w.size();) {
        const uint32_t op = w[at] & 0xffffu, n = w[at] >> 16;
        if (!n || at + n > w.size()) return false;
        if (op == kOpCapability && n >= 2) {
            capabilities_end = at + n;
            has_capability |= w[at + 1] == kTransformFeedback;
        } else if (op == kOpEntryPoint && n >= 3) {
            if (w[at + 1] != 0) return false;   // (the Vertex execution model)
            entries++, entry = w[at + 2], entry_end = at + n;
        } else if (op == kOpExecutionMode && n >= 3 && w[at + 2] == kXfb) {
            return false;
        } else if (op == kOpDecorate && n >= 3 && (w[at + 2] == kXfbBuffer || w[at + 2] == kXfbStride)) {
            return false;
        } else if (op == kOpDecorate && n >= 4 && w[at + 2] == kBuiltIn && w[at + 3] == 0) {
            if (position) return false;
            position = w[at + 1], position_end = at + n;
        } else if (op == kOpMemberDecorate && n >= 5 && w[at + 3] == kBuiltIn && w[at + 4] == 0) {
            return false;   // (the position as a block's member: not Eden's)
        } else if (op == kOpVariable && n >= 4 && position && w[at + 2] == position) {
            storage = w[at + 3];
        }
        at += n;
    }
    if (entries != 1 || !position || storage != 3 /* Output */ || !capabilities_end || capabilities_end > entry_end || entry_end > position_end)
        return false;
    const uint32_t decorations[] = {(4u << 16) | kOpDecorate, position, kXfbBuffer, 0,
                                    (4u << 16) | kOpDecorate, position, kXfbStride, kCaptureBytes,
                                    (4u << 16) | kOpDecorate, position, kOffset,    0};
    const uint32_t mode[] = {(3u << 16) | kOpExecutionMode, entry, kXfb};
    const uint32_t capability[] = {(2u << 16) | kOpCapability, kTransformFeedback};
    w.insert(w.begin() + (ptrdiff_t)position_end, decorations, decorations + 12);   // (from the back: the earlier places stay)
    w.insert(w.begin() + (ptrdiff_t)entry_end, mode, mode + 3);
    if (!has_capability) w.insert(w.begin() + (ptrdiff_t)capabilities_end, capability, capability + 2);
    return true;
}
/// A fragment stage's SPIR-V can discard its fragment (OpKill, OpTerminateInvocation, OpDemoteToHelperInvocation): the
/// draw is a cutout. Grass and leaves are flat cards with most of each card cut away, and a thing between the camera and
/// the player is faded out the same way; the depth they write is what is left, but their triangles are the whole card. In
/// the structure a ray meets the card: Kokiri Forest's ground was black as far from the camera as its grass is drawn, the
/// sun shut out and half the occlusion's rays blocked. Such draws are left out of the structure (RX_VK_RTAO_CUTOUTS=1
/// keeps them, to see what they do): they cast neither occlusion nor the rays' shadows, and still receive both
inline bool spirv_discards(const std::vector<uint32_t>& w) {
    constexpr uint32_t kOpKill = 252, kOpTerminateInvocation = 4416, kOpDemoteToHelperInvocation = 5380;
    if (w.size() < 5 || w[0] != 0x07230203u) return false;
    for (size_t at = 5; at < w.size();) {
        const uint32_t op = w[at] & 0xffffu, n = w[at] >> 16;
        if (!n || at + n > w.size()) return false;
        if (op == kOpKill || op == kOpTerminateInvocation || op == kOpDemoteToHelperInvocation) return true;
        at += n;
    }
    return false;
}
inline bool cutouts_kept(const char* v) { return v && *v && atoi(v) != 0; }
/// RX_VK_RTAO_CUTOUTS_CHECK=<frames>: the cutouts are kept for that many frames, then left out for as many, in turns, so
/// one run's screenshots of a still view show what leaving them out changes (two runs never have the same camera). The
/// frames they are kept in: all with RX_VK_RTAO_CUTOUTS, the even turns with the check, none otherwise
inline int cutouts_check(const char* v) { return v && *v ? clamp_int(atoi(v), 0, 100000) : 0; }
inline bool cutouts_kept_now(bool kept, int check, uint64_t now) { return kept || (check > 0 && ((now / (uint64_t)check) & 1) == 0); }
/// What blocks a ray toward the sun: what the game itself lets cast a shadow. A window's glass is solid in the depth prepass,
/// but the game draws it into none of its shadow maps, so the sun comes through it; a ray stopped by it takes away light the
/// game has (the Temple of Time's hall lost its window light so). The game's casters are learned from its shadow maps' draws:
/// a depth-only draw into a square target is one (the sun's cascades, the place's large cached maps drawn once at a load, a
/// lamp's map), and what it draws is known by its vertex buffer, which a prepass draw of the same thing has too (their
/// indices may be another level of detail's). A prepass draw of nothing the game ever drew into a shadow map goes into a
/// part of the structure that is not opaque: the occlusion's and the bounce's rays meet it, a ray toward the sun or a lamp
/// does not (casters_in_side: which part that is)
inline bool shadow_map_target(uint32_t width, uint32_t height) { return width != 0 && width == height; }
/// RX_VK_RT_SHADOWS_CASTERS (1): 0 has everything in the structure block the sun, as before
inline bool casters_followed(const char* v) { return !(v && *v) || atoi(v) != 0; }
/// The triangles the side holds, beside the capacity: an eighth of it. A draw it has no room for goes with the other part
inline uint32_t side_triangles(uint32_t capacity) { return capacity / 8 < 1024 ? 1024 : capacity / 8; }
/// The casters known are the scene's: most of the last frame's triangles were theirs. Where the game draws no shadow maps of
/// a place, or the list was lost, nearly nothing is a caster, and then everything blocks the sun as before. The say is
/// steady (was: the casters were the scene's until now): it is given at a half and taken back only past three quarters,
/// and a frame that captured nothing leaves it as it was. A view whose share goes to and fro about a half would else have
/// everything block in some frames and the casters alone in the others, and every ray that leaves the side out with it:
/// in the Deku Tree's basement the share was 49.2% and 50.7% as the camera turned, and a torch's shadows came and went
inline bool casters_trusted(uint32_t side, uint32_t all, bool was = false) {
    if (!all) return was;
    return was ? (uint64_t)side * 4 <= (uint64_t)all * 3 : (uint64_t)side * 2 <= all;
}
/// The say is another place's when the slot's last frame is this many back or more (a load, a pause): it begins again
constexpr uint64_t kCastersGap = 30;
/// The structure's two parts. Its opaque part is the casters', always: a ray that leaves out what is not opaque
/// (gl_RayFlagsCullNoOpaqueEXT) meets what the game lets cast a shadow and nothing else. A lamp's rays do so in every place:
/// a lamp's shadows are the casters', whatever share of the scene they are (in the Deku Tree's basement the room's own walls
/// shaded an alcove from a torch in the frames the casters were not trusted, and not in the others). A ray toward the sun
/// does so only while the casters are trusted; else it takes every triangle as opaque (kSunMeetsAll among the rays' flags),
/// as before the rule. The side has room for an eighth of the capacity, so it holds the smaller part: what is no caster's
/// while the casters are trusted (most of the scene theirs), the casters while they are not (casters_in_side), and the
/// other part goes where the mesh draws' triangles are. RX_VK_RT_SHADOWS_CASTERS=0: no parts, everything is opaque
inline bool casters_in_side(bool follow, bool trusted) { return follow && !trusted; }
inline bool goes_to_side(bool caster, bool casters_in_side) { return caster == casters_in_side; }
constexpr int kSunMeetsAll = 128;
/// The vertex buffers remembered at most (the list starts again past it: static casters are then unknown until the next load)
constexpr size_t kCastersMost = 1u << 18;
/// RX_VK_RTAO_SCAN=<size>[:<frames>[:<first>[:<groups>]]]: only a group of <size> of the frame's vertex draws goes into the
/// structure, in the order they are drawn, and the next group every <frames> frames (<groups> of them from draw <first>, then
/// from the start again), so one run's screenshots of a still view show what each group casts: which draw a shadow is from
struct Scan {
    int size = 0, frames = 300, first = 0, groups = 64;   // (size 0: no scan)
};
inline Scan scan_from(const char* v) {
    Scan sc;
    if (!v || !*v) return sc;
    int n[4] = {0, 300, 0, 64}, at = 0;
    for (const char* c = v; at < 4; at++) {
        n[at] = atoi(c);
        while (*c && *c != ':') c++;
        if (!*c) break;
        c++;
    }
    sc.size = clamp_int(n[0], 0, 100000), sc.frames = clamp_int(n[1], 1, 100000);
    sc.first = clamp_int(n[2], 0, 1000000), sc.groups = clamp_int(n[3], 1, 100000);
    return sc;
}
/// The first draw of the group that is kept in a frame, and whether a draw (the frame's nth that could be captured) is of it
inline uint32_t scan_first(const Scan& sc, uint64_t now) {
    return (uint32_t)sc.first + (uint32_t)((now / (uint64_t)sc.frames) % (uint64_t)sc.groups) * (uint32_t)sc.size;
}
inline bool scan_keeps(const Scan& sc, uint64_t now, uint32_t nth) {
    return sc.size <= 0 || (nth >= scan_first(sc, now) && nth - scan_first(sc, now) < (uint32_t)sc.size);
}
/// A draw's topology (VkPrimitiveTopology's number) whose capture is whole triangles, three vertices each: lists, strips and
/// fans (transform feedback writes strips and fans as their triangles). Points and lines would shift the triangles after them
inline bool captured_topology(int topology) { return topology == 3 || topology == 4 || topology == 5; }
/// The triangles such a draw's capture holds at most: transform feedback writes every primitive the vertices make, of every
/// instance. A strip's or a fan's count is the count without primitive restarts (each restart makes it two fewer). The draw
/// gets that many triangles of the frame's capture to itself, so no draw's place depends on what another wrote
inline uint32_t captured_triangles(int topology, uint32_t vertices, uint32_t instances) {
    if (!captured_topology(topology) || !instances) return 0;
    const uint64_t one = topology == 3 ? vertices / 3 : vertices >= 3 ? vertices - 2 : 0;
    const uint64_t all = one * instances;
    return all > 0xffffffffull ? 0xffffffffu : (uint32_t)all;
}
/// Workgroups of shaders/rt_capture.comp for a capture of that many triangles (256 a workgroup, each takes its share of
/// the rest in turns), bounded as the extraction's are
inline uint32_t capture_groups(uint32_t most_triangles) {
    const uint32_t g = (most_triangles + kTrianglesPerGroup - 1) / kTrianglesPerGroup;
    return g < 1 ? 1 : g > 4096 ? 4096 : g;
}

/// The kept world, measured (RX_VK_RT_KEEP=measure; vk_rt.cpp keep_note, keep_pass, keep_read; shaders/rt_keep.comp). The
/// structure is built from everything the frame draws, every frame, though most of a place does not move. Before any of it
/// is kept across frames, this counts what could be: each captured draw is a piece, known by what it draws
/// (piece_identity: its vertex and index buffers, its range and its program) and by which draw of that it is in the frame
/// (piece_key: two draws of the same thing are two pieces); a piece's world-space triangles are written to a pool the
/// first frame it is seen, and compared there with what its draw captures in every later one. The log then says how much
/// of a frame holds still, how much arrives in a frame while the view moves, and how exactly a far triangle comes back to
/// its place. Nothing of it reaches the structure or the picture. 0: off (the default)
inline int keep_from(const char* v) { return v && (!strcmp(v, "measure") || atoi(v) > 0) ? 1 : 0; }
/// RX_VK_RT_KEEP_TRIANGLES: the pool's triangles (2097152: 72 MB of positions)
inline uint32_t keep_triangles(const char* v) { return v && *v ? (uint32_t)clamp_int(atoi(v), 1 << 16, 1 << 23) : 1u << 21; }
/// A frame's captured draws the table has room for, a draw's words in it, and a draw's words of results (rt_keep.comp)
constexpr uint32_t kKeepDraws = 8192, kKeepEntryWords = 4, kKeepResultWords = 12;
/// What a draw's entry asks: its triangles compared with the pool's, written there (its piece's first frame), or counted only
constexpr uint32_t kKeepCompare = 0, kKeepWrite = 1, kKeepCount = 2;
/// A piece holds still while its farthest corner is within this of its kept place: world units, plus so much a unit from
/// the eye (the unprojection of a far triangle is less exact); and it counts as static after this many such frames in a row
constexpr float kKeepTolerance = 0.02f, kKeepToleranceFar = 0.0005f;
constexpr uint32_t kKeepStill = 8;
/// A piece not drawn for this many frames is out of the frame's draws: out of view, or the game draws another in its place
constexpr uint64_t kKeepUnseen = 60;
/// The pieces are another place's when the occlusion's pass was away this many frames (a load)
constexpr uint64_t kKeepGap = 30;
inline uint64_t keep_mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h ^= h >> 30, h *= 0xbf58476d1ce4e5b9ull;
    h ^= h >> 27, h *= 0x94d049bb133111ebull;
    return h ^ (h >> 31);
}
inline uint64_t piece_identity(uint64_t vertices, uint64_t indices, uint32_t first, uint32_t count, int32_t base_vertex, uint32_t instances,
                               uint64_t program) {
    uint64_t h = keep_mix(0x6b65707477726c64ull, vertices);
    h = keep_mix(h, indices), h = keep_mix(h, ((uint64_t)first << 32) | count);
    h = keep_mix(h, ((uint64_t)(uint32_t)base_vertex << 32) | instances);
    return keep_mix(h, program);
}
inline uint64_t piece_key(uint64_t identity, uint32_t nth) { return keep_mix(identity, 0x100000000ull + nth); }
/// Two draws of one model (a field's trees and rocks) have one identity. What tells them apart is the draw's own block, the
/// vertex stage's uniform buffer at this binding (256 bytes in every draw of the scene: where the thing is, and more that
/// changes with the view, so its bytes are no name for it). A thing that holds still has its block at one address frame
/// after frame, and its piece is known by identity and that address; a thing that moves is given its block anew, at an
/// address that comes round every few frames or never: an identity none of whose draws found its piece for kKeepDry
/// frames in a row is known by its draws' order among it instead
constexpr int kKeepOwnBlock = 1;
constexpr uint32_t kKeepDry = 3;
/// A float as a word that sorts as the float does, and back (rt_keep.comp's ordered: a box's corners through atomic min and max)
inline uint32_t ordered_bits(float f) {
    uint32_t u;
    __builtin_memcpy(&u, &f, 4);
    return (u & 0x80000000u) ? ~u : (u | 0x80000000u);
}
inline float from_ordered_bits(uint32_t o) {
    const uint32_t u = (o & 0x80000000u) ? (o & 0x7fffffffu) : ~o;
    float f;
    __builtin_memcpy(&f, &u, 4);
    return f;
}
/// Which of the log's five bands a distance from the kept place is in: up to 0.001, 0.01, 0.1, 1 world unit, or more
inline int keep_band(float off) { return !(off > 0.001f) ? 0 : off <= 0.01f ? 1 : off <= 0.1f ? 2 : off <= 1.0f ? 3 : 4; }
/// A point is in the view: in front of the eye and inside the picture's edges (vp row major, clip = vp * p)
inline bool in_view(const float vp[16], const float p[3]) {
    const float x = vp[0] * p[0] + vp[1] * p[1] + vp[2] * p[2] + vp[3], y = vp[4] * p[0] + vp[5] * p[1] + vp[6] * p[2] + vp[7];
    const float w = vp[12] * p[0] + vp[13] * p[1] + vp[14] * p[2] + vp[15];
    return w > 0.0f && x >= -w && x <= w && y >= -w && y <= w;
}

/// The pieces no longer drawn are looked through every this many frames, and the pool is kept under nine tenths full
constexpr uint64_t kKeepLook = 16;
/// RX_VK_RTAO_EXACT (1): the triangles are placed in the world from their clip x, y and w (exact_unprojection); 0: through
/// the camera's whole inverse, as they were, to compare
inline bool exact_from(const char* v) { return !(v && *v) || atoi(v) != 0; }
/// RX_VK_RTAO_EXACT_CHECK (0; a count of frames): the whole inverse for that many frames, then x, y and w for as many, in
/// turns, so one run's screenshots of a still view show what the placement changes
inline int exact_check(const char* v) { return v && *v ? clamp_int(atoi(v), 0, 100000) : 0; }
inline bool exact_now(bool exact, int check, uint64_t now) { return exact && (check <= 0 || ((now / (uint64_t)check) & 1) != 0); }
/// A clip position's place in the world from its x, y and w alone, for a perspective camera (vp row major, clip = vp *
/// p): those three are a well-conditioned 3x3 of the world's x, y, z, while the depth's share of the full inverse is two
/// large numbers that all but cancel, so a far point comes back a tenth of a unit off, and elsewhere each frame. out: a
/// column-major mat4 M with world = (M * (clip.x, clip.y, clip.w, 1)).xyz. False for a camera whose w says nothing of
/// the place (an orthographic one)
inline bool exact_unprojection(const float vp[16], float out[16]) {
    const double n[3][3] = {{vp[0], vp[1], vp[2]}, {vp[4], vp[5], vp[6]}, {vp[12], vp[13], vp[14]}};
    const double last[3] = {vp[3], vp[7], vp[15]};
    const double det = n[0][0] * (n[1][1] * n[2][2] - n[1][2] * n[2][1]) - n[0][1] * (n[1][0] * n[2][2] - n[1][2] * n[2][0]) +
                       n[0][2] * (n[1][0] * n[2][1] - n[1][1] * n[2][0]);
    double size = 0.0;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) size = std::fabs(n[r][c]) > size ? std::fabs(n[r][c]) : size;
    if (!(std::fabs(det) > 1e-9 * size * size * size) || !std::isfinite(det)) return false;
    double inv[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            const int r1 = (c + 1) % 3, r2 = (c + 2) % 3, c1 = (r + 1) % 3, c2 = (r + 2) % 3;   // (the cofactor of n[c][r])
            inv[r][c] = (n[r1][c1] * n[r2][c2] - n[r1][c2] * n[r2][c1]) / det;
        }
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[c * 4 + r] = (float)inv[r][c];
        out[12 + r] = (float)-(inv[r][0] * last[0] + inv[r][1] * last[1] + inv[r][2] * last[2]);
        out[r * 4 + 3] = 0.0f;
    }
    out[15] = 1.0f;
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(out[i])) return false;
    return true;
}

/// A row-major 4x4 (clip = M * p) as a column-major mat4 for a shader's push constants (world = inv_vp * clip)
inline void column_major(const float m[16], float out[16]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out[c * 4 + r] = m[r * 4 + c];
}

/// B10G11R11 UFLOAT (R11G11B10F): the AO pass reads and writes the scene's target through an R32UI view. An 11-bit float is a
/// half with its low four mantissa bits gone, a 10-bit one a half with five gone; negative or NaN values are 0 here
inline uint32_t half_bits(float f) {
    if (!(f == f) || f <= 0.0f) return 0;
    if (f >= 65504.0f) return 0x7bffu;   // (the largest half; the game's targets never hold infinity on purpose)
    uint32_t u;
    __builtin_memcpy(&u, &f, 4);
    const int e = (int)((u >> 23) & 0xff) - 127 + 15;
    if (e <= 0) return 0;   // (subnormal halves are below what 11 bits keep: 0)
    return (uint32_t)(e << 10) | ((u >> 13) & 0x3ffu);
}
inline float from_half_bits(uint32_t h) {
    const uint32_t e = (h >> 10) & 0x1fu, m = h & 0x3ffu;
    if (e == 0) return m == 0 ? 0.0f : std::ldexp((float)m, -24);
    if (e == 31) return m ? NAN : INFINITY;
    return std::ldexp(1.0f + (float)m / 1024.0f, (int)e - 15);
}
inline uint32_t pack_r11g11b10(float r, float g, float b) {
    return ((half_bits(r) >> 4) & 0x7ffu) | (((half_bits(g) >> 4) & 0x7ffu) << 11) | (((half_bits(b) >> 5) & 0x3ffu) << 22);
}
inline void unpack_r11g11b10(uint32_t v, float rgb[3]) {
    rgb[0] = from_half_bits((v & 0x7ffu) << 4);
    rgb[1] = from_half_bits(((v >> 11) & 0x7ffu) << 4);
    rgb[2] = from_half_bits(((v >> 22) & 0x3ffu) << 5);
}

}   // namespace mkwvk::rt_policy
