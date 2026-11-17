// SPDX-License-Identifier: GPL-3.0-or-later
// The path-traced mode inside a building (docs/ray-tracing.md, "Inside a building"): the pure rules, with no Vulkan in them (tests/test_rt_temple.cpp builds them).
//
// WHAT IS DONE HERE. A temple window is a painted, lattice-textured surface nobody sees through: the owner's decision is that a pane is an emitter of the mode's emissive list (the lamp agent's part: it
// radiates what arrives on its outer face), and the hall is lit by the panes alone. What this file decides is what must NOT let outdoor light in or block the panes' own rays. Two parts, each with a live word
// whose other value is today's behaviour, and BOTH ARE OFF unless asked for: the rules rest on an estimate of being inside and on a shell that is not proven, so they act only when the word or the switch says so.
// The estimate itself and the status line run whenever the mode does, to be read without the rules acting (the path mode's control file, RX_VK_RT_PT_CTL; the environment at the start):
//   shell=0|1 (0)     inside a building the shadow-only casters (the mask bits 0x80 and 0x08: the game's shadow map's stand-ins and shells, the cascades' draws) are left out of the mode's rays' mask (0x9f
//                     becomes 0x17), so that a shell the shadow map has standing in an opening does not close it. The camera's own models, drawn now or kept, are taken as they are (the kept class,
//                     rt_kept_policy.h, is on with this word). "Inside" is an estimate from the camera's own models (Room below), with hysteresis. The panes' rays start outside and use light_ray_mask().
//   roofkeep=0|1 (0)  while inside, the models the camera has drawn are marked as the area's preload set (keepall), so that the roof, once seen, is not forgotten when the camera looks away.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace mkwvk::rt_temple {

struct Live {
    bool shell = false;
    bool roofkeep = false;
    bool operator==(const Live& o) const { return shell == o.shell && roofkeep == o.roofkeep; }
};

inline bool apply_word(const char* w, Live& l) {
    const auto value = [&](const char* name) -> const char* {
        const size_t n = std::strlen(name);
        return !std::strncmp(w, name, n) && w[n] == '=' ? w + n + 1 : nullptr;
    };
    const char* v;
    if ((v = value("shell"))) l.shell = std::atoi(v) != 0;
    else if ((v = value("roofkeep"))) l.roofkeep = std::atoi(v) != 0;
    else return false;
    return true;
}
/// The words of a control file's text (blank, `;` or `,` separated; others are not ours and are left alone): whether one of ours changed the state
inline bool apply_text(const std::string& text, Live& l) {
    const Live before = l;
    size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && std::strchr(" \r\n\t;,", text[at])) at++;
        size_t end = at;
        while (end < text.size() && !std::strchr(" \r\n\t;", text[end])) end++;
        if (end > at) apply_word(text.substr(at, end - at).c_str(), l);
        at = end;
    }
    return !(l == before);
}

/// The mask of the rays of the lamp agent's panes, which start at a pane's outer face and must reach the sun and the sky: the camera's classes alone (0x17), the shadow-only shells out, with the word on
inline uint8_t light_ray_mask(const Live& l) { return l.shell ? 0x17 : 0x9f; }

/// The rays' instance mask inside: the shadow-only bits (0x80 caster, 0x08 cascade) go while the camera is inside a building and the word is on; the mask the path mode chose otherwise stays
inline uint8_t ray_mask(uint8_t base, bool shell_word, bool inside) { return shell_word && inside ? static_cast<uint8_t>(base & ~0x88u) : base; }

struct Box {
    float lo[3], hi[3];
};

constexpr float kRoomDiagonal = 12.0f;   // (metres: a model of the camera's whose box is this big or more can be the building)
constexpr float kRoomHeight = 4.0f;      // (and this tall)
constexpr float kSideMargin = 1.0f;      // (the eye is this far inside its box's sides)
constexpr float kRoofMargin = 3.0f;      // (and this far under its top: a roof above, not the wall's top at head height)
/// Whether a model's box is a roof over the eye: clear above it (2 m), covering it from above, at least 6 m across: what the status calls "a roof known"
inline bool roof_over(const Box& b, const float eye[3]) {
    return b.lo[1] > eye[1] + 2.0f && eye[0] > b.lo[0] && eye[0] < b.hi[0] && eye[2] > b.lo[2] && eye[2] < b.hi[2] && b.hi[0] - b.lo[0] >= 6.0f && b.hi[2] - b.lo[2] >= 6.0f;
}

constexpr uint32_t kEnterFrames = 20, kLeaveFrames = 120;

/// Whether a model's box, as the camera sees it, has the eye inside it like a building: big, tall, the eye clear of its sides and well under its top
inline bool eye_inside(const Box& b, const float eye[3]) {
    const float dx = b.hi[0] - b.lo[0], dy = b.hi[1] - b.lo[1], dz = b.hi[2] - b.lo[2];
    if (std::sqrt(dx * dx + dy * dy + dz * dz) < kRoomDiagonal || dy < kRoomHeight) return false;
    return eye[0] > b.lo[0] + kSideMargin && eye[0] < b.hi[0] - kSideMargin && eye[2] > b.lo[2] + kSideMargin && eye[2] < b.hi[2] - kSideMargin && eye[1] > b.lo[1] && eye[1] < b.hi[1] - kRoofMargin;
}

/// The estimate, a frame at a time: boxes of the camera's models are added as they are placed, `frame` decides. Entering takes kEnterFrames frames in a row, leaving kLeaveFrames (a doorway, a look at the sky)
struct Room {
    bool inside = false;
    uint32_t streak = 0;
    bool seen_now = false, roof_now = false, roof_known = false;
    void add(const Box& b, const float eye[3]) { seen_now = seen_now || eye_inside(b, eye), roof_now = roof_now || roof_over(b, eye); }
    /// Returns whether inside after this frame
    bool frame() {
        const bool want = seen_now;
        roof_known = roof_now, seen_now = roof_now = false;
        if (want == inside) {
            streak = 0;
        } else if (++streak >= (want ? kEnterFrames : kLeaveFrames)) {
            inside = want, streak = 0;
        }
        return inside;
    }
};

constexpr uint64_t kMarkEvery = 120;   // (frames: while inside, the remembered models are marked again, for what the camera has seen since)
inline bool mark_due(const Live& l, bool inside, uint64_t frame, uint64_t last) { return l.roofkeep && inside && (last == 0 || frame - last >= kMarkEvery); }

}  // namespace mkwvk::rt_temple
