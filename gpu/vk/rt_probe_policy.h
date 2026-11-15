/* The ray-tracing geometry probe's rules (vk_rt_probe.cpp), as plain functions: which frames it reads back, how a mesh
   program's fallback records are read as triangles, and whether a draw stood still since the probe frame before. No Vulkan:
   tests/test_rt_probe.cpp checks them.

   Longshot replays the game's draws and keeps no scene of its own; a ray tracer needs one, as world-space triangles. The world
   is drawn by task and mesh programs, whose triangles exist only inside the mesh shader, so the one place they can be read is
   the no-mesh-shader fallback (vk_draw.cpp fallback_record): it runs the mesh stage as a compute dispatch that writes one
   record a triangle corner, a validity word and then the mesh stage's output words, the clip-space position among them. On a
   probe frame those records are copied to the CPU and read: how many triangles each draw made, whether their positions
   unproject to finite world points through the frame's camera, and whether the same draw gives the same world points on the
   next probe frame (static geometry an acceleration structure could keep between frames). */
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace mkwvk::rt_probe {

constexpr uint32_t kNoLine = 0xFFu;
constexpr uint32_t kNoPosition = 0xFFFFFFFFu;
constexpr uint32_t kHeaderWords = 8;   // (Shader::Backend::SPIRV::MESH_FALLBACK_HEADER_WORDS)
constexpr uint32_t kDrawWord = 0;      // (MESH_FALLBACK_DRAW_WORD: the records taken that fit, the draw's vertex count)
constexpr uint32_t kAllocWord = 4;     // (MESH_FALLBACK_ALLOC_WORD: the records taken, those that did not fit too)

/// The probe frames: one every `every` frames, in the middle of the period (as the other traces, RX_VK_DLSS_TRACE). Under
/// kMinEvery a frame could be read back while the next probe frame's copies are still in flight (free_dead waits 4 frames).
constexpr uint64_t kMinEvery = 8;
inline uint64_t period(int every) { return every < (int)kMinEvery ? kMinEvery : (uint64_t)every; }
inline bool probe_frame(uint64_t frame, int every) {
    const uint64_t p = period(every);
    return frame % p == p / 2;
}

/// Which record words hold the clip-space position: the line of PositionX, Y, Z and W, a byte each (kNoLine: not written).
/// lines: the mesh stage's vertex lines as IR attribute numbers (Shader::MeshInfo::vertex_lines); position_x: IR::Attribute::PositionX
inline uint32_t pack_position_lines(const uint32_t* lines, size_t n, uint32_t position_x) {
    uint32_t packed = kNoPosition;
    for (size_t i = 0; i < n && i < kNoLine; i++) {
        if (lines[i] < position_x || lines[i] > position_x + 3) continue;
        const uint32_t k = lines[i] - position_x;
        packed = (packed & ~(0xFFu << (k * 8))) | ((uint32_t)i << (k * 8));
    }
    return packed;
}
inline uint32_t position_line(uint32_t packed, int k) { return (packed >> (k * 8)) & 0xFFu; }
inline bool has_position(uint32_t packed) {
    for (int k = 0; k < 4; k++)
        if (position_line(packed, k) == kNoLine) return false;
    return true;
}

/// A fallback program's records as the probe reads them
struct Layout {
    uint32_t words = 1;                 // a record's words (Program::fallback_record_words: validity, then the lines)
    uint32_t corners = 3;               // a primitive's records (3: triangles)
    uint32_t position = kNoPosition;    // pack_position_lines
};

/// What one draw's read-back says
struct Stats {
    uint32_t taken = 0;        // records the mesh workgroups took
    uint32_t fit = 0;          // of those, the ones that fit the buffer: the drawn vertices
    uint32_t read = 0;         // records the copy held (a copy cap can cut them short)
    uint32_t valid = 0;        // of the read, written ones (validity word 1)
    uint32_t primitives = 0;   // fit / corners
    uint32_t finite = 0;       // valid records whose world point is finite
    float clip_w_min = std::numeric_limits<float>::infinity(), clip_w_max = -std::numeric_limits<float>::infinity();
    float box_min[3] = {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
                        std::numeric_limits<float>::infinity()};
    float box_max[3] = {-std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                        -std::numeric_limits<float>::infinity()};
    double sum[3] = {0, 0, 0};   // of the finite world points (their centroid: sum / finite)
};

/// The inverse of a row-major 4x4 (clip = M * p), Gauss-Jordan in double; false when m is not finite or singular
inline bool invert(const float m[16], float out[16]) {
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(m[i])) return false;
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
        if (std::fabs(a[p][c]) < 1e-12) return false;
        if (p != c)
            for (int k = 0; k < 8; k++) {
                const double t = a[p][k];
                a[p][k] = a[c][k], a[c][k] = t;
            }
        const double inv = 1.0 / a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] *= inv;
        for (int r = 0; r < 4; r++) {
            if (r == c || a[r][c] == 0.0) continue;
            const double f = a[r][c];
            for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            const double v = a[r][c + 4];
            if (!std::isfinite(v) || std::fabs(v) > std::numeric_limits<float>::max()) return false;
            out[r * 4 + c] = (float)v;
        }
    return true;
}

/// A clip-space point through the inverse view-projection to a world point; false when it has no finite one (w 0)
inline bool unproject(const float inv_vp[16], const float clip[4], float world[3]) {
    double h[4];
    for (int r = 0; r < 4; r++) {
        h[r] = 0;
        for (int c = 0; c < 4; c++) h[r] += (double)inv_vp[r * 4 + c] * clip[c];
    }
    if (!std::isfinite(h[3]) || std::fabs(h[3]) < 1e-20) return false;
    for (int k = 0; k < 3; k++) {
        const double v = h[k] / h[3];
        if (!std::isfinite(v) || std::fabs(v) > std::numeric_limits<float>::max()) return false;
        world[k] = (float)v;
    }
    return true;
}

inline float as_float(uint32_t w) {
    float f;
    static_assert(sizeof f == sizeof w);
    std::memcpy(&f, &w, sizeof f);
    return f;
}

/// One draw's copied records read. buf: the copy, the header first; buf_words: the words the copy holds. inv_vp: the frame's
/// inverse view-projection (nullptr: no camera, the clip w is read and nothing unprojected)
inline void read_records(const uint32_t* buf, size_t buf_words, const Layout& l, const float* inv_vp, Stats& s) {
    s = Stats{};
    if (buf_words < kHeaderWords || l.words == 0) return;
    s.taken = buf[kAllocWord];
    s.fit = buf[kDrawWord];
    const uint32_t corners = l.corners ? l.corners : 1;
    s.primitives = s.fit / corners;
    const size_t held = (buf_words - kHeaderWords) / l.words;
    s.read = (uint32_t)(held < s.fit ? held : s.fit);
    const bool positions = has_position(l.position);
    for (uint32_t r = 0; r < s.read; r++) {
        const uint32_t* rec = buf + kHeaderWords + (size_t)r * l.words;
        if (rec[0] != 1) continue;
        s.valid++;
        if (!positions) continue;
        float clip[4];
        bool ok = true;
        for (int k = 0; k < 4 && ok; k++) {
            const uint32_t line = position_line(l.position, k);
            ok = 1 + line < l.words;
            if (ok) clip[k] = as_float(rec[1 + line]);
        }
        if (!ok || !std::isfinite(clip[3])) continue;
        if (clip[3] < s.clip_w_min) s.clip_w_min = clip[3];
        if (clip[3] > s.clip_w_max) s.clip_w_max = clip[3];
        if (!inv_vp) continue;
        float world[3];
        if (!unproject(inv_vp, clip, world)) continue;
        s.finite++;
        for (int k = 0; k < 3; k++) {
            if (world[k] < s.box_min[k]) s.box_min[k] = world[k];
            if (world[k] > s.box_max[k]) s.box_max[k] = world[k];
            s.sum[k] += world[k];
        }
    }
}

/// Whether a draw's world points stood still between two probe frames: the same count of finite points, and a box and
/// centroid within `tolerance` of each other, in world units. (Not a hash of the points: the camera moves between the frames,
/// so each point comes back through a different inverse with a rounding of its own)
inline bool same_place(const Stats& a, const Stats& b, float tolerance) {
    if (a.finite == 0 || a.finite != b.finite) return false;
    for (int k = 0; k < 3; k++) {
        if (std::fabs(a.box_min[k] - b.box_min[k]) > tolerance || std::fabs(a.box_max[k] - b.box_max[k]) > tolerance) return false;
        if (std::fabs(a.sum[k] / a.finite - b.sum[k] / b.finite) > tolerance) return false;
    }
    return true;
}

/// The camera block as the game binds it (vk_temporal.cpp temporal_note_scene_draw): 0x230 bytes at least, the target's size at
/// 0x120, the projection at 0x70 with its w row (0, 0, -1, 0) at 0xa0, and the view-projection at 0x30 (row major, clip = M * p)
constexpr uint32_t kCameraBytes = 0x230;
inline bool camera_block(const float* c, uint32_t width, uint32_t height, float vp[16]) {
    if (c[0x120 / 4] != (float)width || c[0x124 / 4] != (float)height) return false;
    if (c[0xa0 / 4] != 0.0f || c[0xa4 / 4] != 0.0f || c[0xa8 / 4] != -1.0f || c[0xac / 4] != 0.0f) return false;
    for (int i = 0; i < 16; i++) {
        vp[i] = c[0x30 / 4 + i];
        if (!std::isfinite(vp[i])) return false;
    }
    return true;
}

/// The copy of one draw's records: the header and up to `cap` bytes of records, never past the buffer
inline uint64_t copy_bytes(uint64_t records_bytes, uint64_t cap) {
    const uint64_t header = (uint64_t)kHeaderWords * 4;
    if (records_bytes <= header) return records_bytes;
    const uint64_t body = records_bytes - header;
    return header + (body < cap ? body : cap);
}

}   // namespace mkwvk::rt_probe
