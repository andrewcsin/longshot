// The fog volume's arithmetic as plain functions (ours, not #727's; rt_volume.glsl and rt_volume_fill.comp are the same arithmetic on the GPU, docs/ray-tracing.md, The fog volume). Nothing of Vulkan here, so that
// tests/test_rt_volume.py can build and run them on the CPU with a synthetic volume: a lit slab in a dark box, an eye's ray through it against the composite's formula, a ray beside it, a ray across it from a
// surface, a camera turned away (the store keeps what it had), a camera that moved (cells that change hands start empty).
//
// The composite 1a7482c0ec9991ea (read in its SPIR-V; the run play-1118-125126's dump has its block c4 and its textures):
//     colour = scene * exp2(-tau(d)) + I(d)
//     tau(d) = tex(c2+0x28)(u * c4[384], v * c4[385], slice(d)).rgb * min(d / c4[380], 1)     (R11G11B10F, 128 x 72 x 96: the optical depth, base 2, cumulative from the eye)
//     I(d)   = tex(c2+0x20)(same).rgb * min(d / c4[380], 1)                                    (the in-scatter that arrives at the eye, attenuated on its way)
//     slice(d) = ((log2(clamp(d, n, f)) - log2 n) / (log2 f - log2 n)) ^ (1 / c4[382]) * c4[386]      n = c4[380], f = c4[381]
// c4[380 .. 386] in the dump: near 1, far 200, exponent 1, all the scales 1.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mkwvk::rt_volume {

struct Rgb {
    float r = 0, g = 0, b = 0;
};
inline Rgb operator+(Rgb a, Rgb b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
inline Rgb operator-(Rgb a, Rgb b) { return {a.r - b.r, a.g - b.g, a.b - b.b}; }
inline Rgb operator*(Rgb a, float s) { return {a.r * s, a.g * s, a.b * s}; }
inline Rgb operator*(Rgb a, Rgb b) { return {a.r * b.r, a.g * b.g, a.b * b.b}; }
inline float mean(Rgb a) { return (a.r + a.g + a.b) / 3.0f; }

/// c4[380 .. 386]
struct Block {
    float near_ = 1.0f, far_ = 200.0f, exponent = 1.0f, u_scale = 1.0f, v_scale = 1.0f, slice_scale = 1.0f;
};
inline float slice_of(const Block& c, float d) {
    const float s = (std::log2(std::min(std::max(d, c.near_), c.far_)) - std::log2(c.near_)) / (std::log2(c.far_) - std::log2(c.near_));
    return std::exp2(std::log2(std::max(s, 1e-6f)) / c.exponent) * c.slice_scale;
}
/// The depth of a slice coordinate (the inverse of slice_of between near and far)
inline float depth_of(const Block& c, float slice) {
    const float s = std::pow(std::max(slice / c.slice_scale, 0.0f), c.exponent);
    return std::exp2(std::log2(c.near_) + s * (std::log2(c.far_) - std::log2(c.near_)));
}
inline float ramp(const Block& c, float d) { return std::min(std::max(d / c.near_, 0.0f), 1.0f); }

/// The camera: its place, its axes (unit: forward, right, up) and the tangents of its half angles. A world point's texture coordinate (y down, as the composite's) and its linear depth
struct Camera {
    float eye[3]{0, 0, 0}, fwd[3]{0, 0, 1}, right[3]{1, 0, 0}, up[3]{0, 1, 0};
    float tan_x = 0.6f, tan_y = 0.35f;
};
inline float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
struct Place {
    bool in_front = false, in_view = false;
    float u = 0, v = 0, d = 0;
};
inline Place project(const Camera& c, const float x[3]) {
    const float rel[3] = {x[0] - c.eye[0], x[1] - c.eye[1], x[2] - c.eye[2]};
    Place p;
    p.d = dot3(rel, c.fwd);
    p.in_front = p.d > 1e-4f;
    if (!p.in_front) return p;
    p.u = 0.5f + 0.5f * dot3(rel, c.right) / (p.d * c.tan_x);
    p.v = 0.5f - 0.5f * dot3(rel, c.up) / (p.d * c.tan_y);
    p.in_view = p.u > 0 && p.u < 1 && p.v > 0 && p.v < 1;
    return p;
}
/// The length of the view ray per unit of depth at a texture coordinate
inline float ray_stretch(const Camera& c, float u, float v) {
    const float sx = (2 * u - 1) * c.tan_x, sy = -(2 * v - 1) * c.tan_y;
    return std::sqrt(1.0f + sx * sx + sy * sy);
}

/// A 3D texture of the two volumes (what the game's textures are), trilinear, clamped: the raw values tex28 (optical depth) and tex20 (in-scatter) at (u * u_scale, v * v_scale, slice)
struct Volumes {
    int nx = 0, ny = 0, nz = 0;
    std::vector<Rgb> tau_tex, ins_tex;
    Rgb at(const std::vector<Rgb>& t, float x, float y, float z) const {   // (x, y, z in 0..1 of the texture: the texel centres at (i + 0.5) / n)
        const float fx = std::min(std::max(x * nx - 0.5f, 0.0f), nx - 1.0f), fy = std::min(std::max(y * ny - 0.5f, 0.0f), ny - 1.0f), fz = std::min(std::max(z * nz - 0.5f, 0.0f), nz - 1.0f);
        const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy), z0 = static_cast<int>(fz);
        const int x1 = std::min(x0 + 1, nx - 1), y1 = std::min(y0 + 1, ny - 1), z1 = std::min(z0 + 1, nz - 1);
        const float ax = fx - x0, ay = fy - y0, az = fz - z0;
        const auto g = [&](int i, int j, int k) { return t[(static_cast<size_t>(k) * ny + j) * nx + i]; };
        Rgb out;
        for (int k = 0; k < 2; k++)
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) out = out + g(i ? x1 : x0, j ? y1 : y0, k ? z1 : z0) * ((i ? ax : 1 - ax) * (j ? ay : 1 - ay) * (k ? az : 1 - az));
        return out;
    }
};
/// The composite's cumulative values at a texture coordinate and a depth
inline void cumulative(const Block& c, const Volumes& vol, float u, float v, float d, Rgb& tau, Rgb& ins) {
    const float uu = std::min(std::max(u, 0.0f), 1.0f) * c.u_scale, vv = std::min(std::max(v, 0.0f), 1.0f) * c.v_scale, ss = slice_of(c, d);
    const float w = ramp(c, d);
    tau = vol.at(vol.tau_tex, uu, vv, ss / std::max(c.slice_scale, 1e-6f)) * w;
    ins = vol.at(vol.ins_tex, uu, vv, ss / std::max(c.slice_scale, 1e-6f)) * w;
}
/// The composite's colour for a scene colour at depth d
inline Rgb composite(Rgb scene, Rgb tau, Rgb ins) { return {scene.r * std::exp2(-tau.r) + ins.r, scene.g * std::exp2(-tau.g) + ins.g, scene.b * std::exp2(-tau.b) + ins.b}; }

// ---- the store: three toroidal levels of 64^3 cells ---------------------------------------------------------------------------------------------------------------------------------------------------------

constexpr int kDim = 64, kLevels = 3;
struct Texel {
    Rgb iota;            // (the in-scatter per metre, picture units)
    float kappa = 0;     // (the extinction per metre, base 2)
    bool stale = false;  // (kept from an earlier frame: the sign of the alpha on the GPU)
};
struct Store {
    float cell0 = 0.5f;
    std::vector<Texel> texels = std::vector<Texel>(static_cast<size_t>(kDim) * kDim * kDim * kLevels);
    std::vector<uint32_t> owner = std::vector<uint32_t>(static_cast<size_t>(kDim) * kDim * kDim * kLevels, 0);
    float cell(int level) const { return cell0 * (level == 0 ? 1.0f : level == 1 ? 4.0f : 16.0f); }
    static size_t slot(int level, int x, int y, int z) { return ((static_cast<size_t>(level) * kDim + (z & 63)) * kDim + (y & 63)) * kDim + (x & 63); }
    static uint32_t who(int x, int y, int z, int level) { return static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^ static_cast<uint32_t>(z) * 83492791u ^ static_cast<uint32_t>(level + 1) * 2654435761u; }
};
struct FillCounts {
    uint32_t fresh = 0, kept = 0, changed_hands = 0, empty_new = 0;
};
/// rt_volume_fill.comp over every cell of every level: the cells the frustum holds take the volumes' local densities, the others keep their last value (stale); a cell that changes hands starts empty.
/// clear: the loading screen's reset (every cell starts empty); keep: volstore (0 keeps nothing)
inline FillCounts fill(Store& st, const Block& c, const Volumes& vol, const Camera& cam, bool clear, bool keep = true, float mix = 0.3f) {
    FillCounts n;
    for (int l = 0; l < kLevels; l++) {
        const float cell = st.cell(l);
        const int snap[3] = {static_cast<int>(std::floor(cam.eye[0] / cell)), static_cast<int>(std::floor(cam.eye[1] / cell)), static_cast<int>(std::floor(cam.eye[2] / cell))};
        for (int sz = 0; sz < kDim; sz++)
            for (int sy = 0; sy < kDim; sy++)
                for (int sx = 0; sx < kDim; sx++) {
                    const int base[3] = {snap[0] - 32, snap[1] - 32, snap[2] - 32};
                    const int world[3] = {base[0] + ((sx - base[0]) & 63), base[1] + ((sy - base[1]) & 63), base[2] + ((sz - base[2]) & 63)};
                    const size_t at = Store::slot(l, sx, sy, sz);
                    const uint32_t who = Store::who(world[0], world[1], world[2], l);
                    const bool owned = st.owner[at] == who && !clear && keep;
                    Texel old = owned ? st.texels[at] : Texel{};
                    if (!owned) st.owner[at] = who, n.changed_hands++;
                    const float x[3] = {(world[0] + 0.5f) * cell, (world[1] + 0.5f) * cell, (world[2] + 0.5f) * cell};
                    const Place p = project(cam, x);
                    bool fresh = false;
                    Texel value = old;
                    if (p.in_view && p.d > c.near_ && p.d < c.far_) {
                        const float h = std::max(0.5f * cell, 0.01f * p.d);
                        const float d0 = std::max(p.d - h, c.near_), d1 = std::min(p.d + h, c.far_);
                        const float length_ray = (d1 - d0) * ray_stretch(cam, p.u, p.v);
                        if (d1 > d0 && length_ray > 1e-4f) {
                            Rgb t0, i0, t1, i1;
                            cumulative(c, vol, p.u, p.v, d0, t0, i0);
                            cumulative(c, vol, p.u, p.v, d1, t1, i1);
                            const Rgb dt = {std::max(t1.r - t0.r, 0.0f), std::max(t1.g - t0.g, 0.0f), std::max(t1.b - t0.b, 0.0f)};
                            const Rgb di = {std::max(i1.r - i0.r, 0.0f), std::max(i1.g - i0.g, 0.0f), std::max(i1.b - i0.b, 0.0f)};
                            Texel nv;
                            nv.kappa = std::min(mean(dt) / length_ray, 32.0f);
                            const float tau_mid = std::min(mean((t0 + t1) * 0.5f), 6.0f);
                            nv.iota = di * (std::exp2(tau_mid) / length_ray);
                            nv.iota.r = std::min(nv.iota.r, 64.0f), nv.iota.g = std::min(nv.iota.g, 64.0f), nv.iota.b = std::min(nv.iota.b, 64.0f);
                            value = owned ? Texel{old.iota * (1 - mix) + nv.iota * mix, old.kappa * (1 - mix) + nv.kappa * mix, false} : nv;
                            fresh = true;
                        }
                    }
                    value.stale = !fresh;
                    st.texels[at] = value;
                    if (fresh) n.fresh++;
                    else if (owned) n.kept++;
                    else n.empty_new++;
                }
    }
    return n;
}
/// rt_volume.glsl rt_volume_level / rt_volume_at: the level whose inner window (30 cells each way of the eye) holds the place, -1 where none does; and the texel there
inline int level_of(const Store& st, const float eye[3], const float x[3]) {
    float cell = st.cell0;
    for (int l = 0; l < kLevels; l++, cell *= 4.0f)
        if (std::fabs(x[0] - eye[0]) < 30 * cell && std::fabs(x[1] - eye[1]) < 30 * cell && std::fabs(x[2] - eye[2]) < 30 * cell) return l;
    return -1;
}
inline const Texel* texel_at(const Store& st, const float eye[3], const float x[3], int* level_out = nullptr) {
    const int l = level_of(st, eye, x);
    if (level_out) *level_out = l;
    if (l < 0) return nullptr;
    const float cell = st.cell(l);
    return &st.texels[Store::slot(l, static_cast<int>(std::floor(x[0] / cell)), static_cast<int>(std::floor(x[1] / cell)), static_cast<int>(std::floor(x[2] / cell)))];
}
/// rt_volume_march's steps for a segment of `len` metres: one for each two cells of the finest level, at most `steps`, half of that (rounded up) where the indirect light is traced at full size (`scale` 1)
inline int march_steps(float len, float cell0, int steps, int scale) {
    int n = std::min(std::max(static_cast<int>(std::ceil(len / (2.0f * cell0))), 1), std::min(std::max(steps, 1), 16));
    if (scale <= 1) n = std::max(1, (n + 1) / 2);
    return n;
}
constexpr float kEscapeCap = 96.0f;   // (the longest march of an escaping ray, metres)
struct March {
    Rgb T{1, 1, 1}, S;
    uint32_t steps_fresh = 0, steps_stale = 0, steps_outside = 0;
    Rgb gathered_fresh, gathered_stale;
};
/// rt_volume_march: `steps` steps of a segment from `from` along the unit `dir` for `len` metres, the dither `jitter` (0..1) of the first step
inline March march(const Store& st, const float eye[3], const float from[3], const float dir[3], float len, int steps, float jitter, float far_plane) {
    March m;
    len = std::min(len, far_plane);
    if (!(len > 0)) return m;
    const float ds = len / steps;
    for (int i = 0; i < steps; i++) {
        const float t = ds * (i + jitter);
        const float x[3] = {from[0] + dir[0] * t, from[1] + dir[1] * t, from[2] + dir[2] * t};
        const Texel* tx = texel_at(st, eye, x);
        if (!tx) {
            m.steps_outside++;
            continue;
        }
        (tx->stale ? m.steps_stale : m.steps_fresh)++;
        const float seg = tx->kappa * ds * 0.6931472f;
        const float lit = seg > 1e-4f ? (1.0f - std::exp(-seg)) / (tx->kappa * 0.6931472f) : ds;
        const Rgb add = m.T * tx->iota * lit;
        m.S = m.S + add;
        (tx->stale ? m.gathered_stale : m.gathered_fresh) = (tx->stale ? m.gathered_stale : m.gathered_fresh) + add;
        const float tr = std::exp2(-tx->kappa * ds);
        m.T = m.T * tr;
    }
    return m;
}

// ---- the calibration against the composite (rt_volume_cal.comp is this arithmetic on the GPU; vk_rt_path.cpp volume_fill, docs/ray-tracing.md, The fog volume) ---------------------------------------------------------
// 4096 pixels of a frame march the eye's own segment through the store and read what the composite adds there (I): the sums are the light the march gathered (m) and I, in three depth bands, and the per-pixel ratio's
// first two moments. With volcal on the fill scales the in-scatter by f (only when the last frame trusted it); the check then reads m / I = f_used / unit, so the unit is f_used / (m / I) and f follows it, smoothed.
// A ratio that is not tight (cv over 0.5) or that changes with depth (the dearest band over the cheapest by more than 1.3) is a conversion wrong in form, not a unit: volcal then applies nothing (f_use = 1) and says so.
struct CalSums {
    uint32_t n = 0;
    double sum_i = 0, sum_m = 0;                     // (I, and the light the march gathered, over the n pixels)
    uint32_t bn[3] = {0, 0, 0};                      // (the depth bands: under 6 m, 6 to 20 m, over 20 m)
    double bi[3] = {0, 0, 0}, bm[3] = {0, 0, 0};
    double sum_r = 0, sum_r2 = 0;                    // (the per-pixel ratio m / I, held to 0 .. 8, and its square)
};
inline int cal_band(float d) { return d < 6.0f ? 0 : d < 20.0f ? 1 : 2; }
/// one pixel into the sums
inline void cal_add(CalSums& s, float depth, float i, float m) {
    const int b = cal_band(depth);
    s.n++, s.sum_i += i, s.sum_m += m, s.bn[b]++, s.bi[b] += i, s.bm[b] += m;
    const double r = std::min(std::max(i > 0 ? static_cast<double>(m) / i : 0.0, 0.0), 8.0);
    s.sum_r += r, s.sum_r2 += r * r;
}
constexpr uint32_t kCalMinPixels = 64, kCalMinBand = 24;
constexpr float kCalMaxSpread = 0.5f, kCalMaxTrend = 1.3f, kCalSmooth = 0.1f, kCalBound = 256.0f;
struct Cal {
    float f = 1.0f;                // (the factor the store's in-scatter is scaled by, once trusted)
    bool primed = false, trusted = false, bounded = false;
    float raw = 1.0f;              // (m / I with no factor: what the store reads before it is scaled)
    float spread = 0.0f;           // (the per-pixel ratio's standard deviation over its mean)
    float band[3] = {0, 0, 0};     // (the ratio by depth band with no factor, 0 where the band had too few pixels)
    float trend = 1.0f;            // (the largest band ratio over the smallest)
};
/// one frame's sums into the state; `on` is volcal (the fill applied f if the frame before trusted it). Fewer than kCalMinPixels: the state is held as it is.
inline void cal_update(Cal& c, bool on, const CalSums& s) {
    if (s.n < kCalMinPixels || !(s.sum_i > 0)) return;
    const float f_use = on && c.trusted ? c.f : 1.0f;
    const double m = s.sum_m / s.sum_i;
    c.raw = static_cast<float>(m / f_use);
    const double mean_r = s.sum_r / s.n, var = s.sum_r2 / s.n - mean_r * mean_r;
    c.spread = static_cast<float>(std::sqrt(std::max(var, 0.0)) / std::max(mean_r, 1e-6));
    float lo = 1e30f, hi = 0.0f;
    int present = 0;
    for (int b = 0; b < 3; b++) {
        c.band[b] = s.bn[b] >= kCalMinBand && s.bi[b] > 0 ? static_cast<float>(s.bm[b] / s.bi[b] / f_use) : 0.0f;
        if (c.band[b] > 0) lo = std::min(lo, c.band[b]), hi = std::max(hi, c.band[b]), present++;
    }
    c.trend = present >= 2 ? hi / lo : 1.0f;
    const bool good = m > 1e-4 && c.spread <= kCalMaxSpread && c.trend <= kCalMaxTrend;
    const double want = f_use / std::max(m, 1e-9);
    const double bounded = std::min(std::max(want, 1.0 / kCalBound), static_cast<double>(kCalBound));
    c.bounded = bounded != want;
    c.f = c.primed ? static_cast<float>(std::exp(std::log(static_cast<double>(c.f)) + kCalSmooth * (std::log(bounded) - std::log(static_cast<double>(c.f))))) : static_cast<float>(bounded);
    c.primed = true;
    c.trusted = good;
}

}  // namespace mkwvk::rt_volume
