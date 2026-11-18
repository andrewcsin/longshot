"""The fog volume's arithmetic on the CPU with a synthetic volume (gpu/vk/rt_volume_math.h: the same arithmetic as rt_volume.glsl and rt_volume_fill.comp).

A lit slab in a dark box: a medium of extinction 0.2 per metre (base 2) and in-scatter 0.05 per metre in x, y in -2..2 and z in 8..12, nothing elsewhere, seen by a camera at the origin looking down +z. The game's two
cumulative volumes (the optical depth and the in-scatter that arrives at the eye) are made from it as the froxel passes would make them (32 x 18 x 48 texels instead of 128 x 72 x 96, the composite's slice
mapping with near 1, far 200, exponent 1: the dump's block), the store is filled from them, and:

  A. the eye's ray through the slab, marched from the camera, gathers what the composite's formula gives for the eye at that depth: the in-scatter I(d) and the transmittance exp2(-tau(d)), from the volumes
     as the composite samples them and from the closed form (a slab of 4 m: T = 2^-0.8, S = 0.05 (1 - T) / (0.2 ln 2));
  B. a ray beside the slab (x = 4, inside the frustum) gathers nothing and is not attenuated;
  C. a ray across the slab from a surface below it (a ray of the mode's: not the eye's) gathers the same closed form, though no view ray runs that way;
  D. the camera turned away (the slab outside its frustum): the store keeps what it had (the cells are stale, the gather the same), and with the store off (volstore=0) nothing is kept;
  E. a camera far away (the slab outside every level): the ray is outside the store and gathers nothing; the counts of the fill say what changed hands;
  F. the slice mapping: monotonic, its inverse, the dump's block (near 1, far 200, exponent 1) at d = 1 and 200, and an exponent other than 1 (the Deku Tree's moved from 0.67 to 1).

python -I -B tests/test_rt_volume_math.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include <cstdio>
#include <cmath>
#include "rt_volume_math.h"
using namespace mkwvk::rt_volume;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b, tol) do { const double aa = (a), bb = (b); if (!(std::fabs(aa - bb) <= (tol) * std::max(std::fabs(bb), 1e-3))) { std::printf("FAIL line %d: %s = %g, %s = %g (tolerance %g)\n", __LINE__, #a, aa, #b, bb, (double)(tol)); fails++; } } while (0)

static float kappa0 = 0.2f, iota0 = 0.05f;
static bool in_slab(const float x[3]) { return std::fabs(x[0]) < 2 && std::fabs(x[1]) < 2 && x[2] > 8 && x[2] < 12; }

// the volumes the froxel passes would make: cumulative along each texel's view ray up to the texel's depth
static Volumes make_volumes(const Block& c, const Camera& cam) {
    Volumes v;
    v.nx = 32, v.ny = 18, v.nz = 48;
    v.tau_tex.resize(static_cast<size_t>(v.nx) * v.ny * v.nz), v.ins_tex.resize(v.tau_tex.size());
    for (int k = 0; k < v.nz; k++)
        for (int j = 0; j < v.ny; j++)
            for (int i = 0; i < v.nx; i++) {
                const float u = (i + 0.5f) / v.nx, vv = (j + 0.5f) / v.ny, d = depth_of(c, (k + 0.5f) / v.nz);
                const float sx = (2 * u - 1) * cam.tan_x, sy = -(2 * vv - 1) * cam.tan_y;
                const float r[3] = {cam.fwd[0] + sx * cam.right[0] + sy * cam.up[0], cam.fwd[1] + sx * cam.right[1] + sy * cam.up[1], cam.fwd[2] + sx * cam.right[2] + sy * cam.up[2]};
                const float stretch = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
                double tau = 0, ins = 0;
                const int n = 400;
                for (int s = 0; s < n; s++) {   // (depth steps from 0 to d)
                    const float dd = d * (s + 0.5f) / n;
                    const float x[3] = {cam.eye[0] + r[0] * dd, cam.eye[1] + r[1] * dd, cam.eye[2] + r[2] * dd};
                    const double len = static_cast<double>(stretch) * d / n;
                    if (in_slab(x)) {
                        ins += iota0 * std::exp2(-tau) * len;
                        tau += kappa0 * len;
                    }
                }
                const float w = ramp(c, d);
                const size_t at = (static_cast<size_t>(k) * v.ny + j) * v.nx + i;
                v.tau_tex[at] = Rgb{static_cast<float>(tau) / w, static_cast<float>(tau) / w, static_cast<float>(tau) / w};
                v.ins_tex[at] = Rgb{static_cast<float>(ins) / w, static_cast<float>(ins) / w, static_cast<float>(ins) / w};
            }
    return v;
}

int main() {
    Block c;   // the dump's block: near 1, far 200, exponent 1, scales 1
    Camera cam;
    const Volumes vol = make_volumes(c, cam);
    Store st;
    const FillCounts first = fill(st, c, vol, cam, true);
    CHECK(first.fresh > 1000 && first.empty_new > 0);
    const float eye[3] = {0, 0, 0};
    const double T_slab = std::exp2(-kappa0 * 4.0), S_slab = iota0 * (1 - T_slab) / (kappa0 * std::log(2.0));

    // A. the eye's ray through the slab: marched from the camera to depth 15
    {
        const float dir[3] = {0, 0, 1};
        const March m = march(st, eye, eye, dir, 15.0f, 64, 0.5f, 200.0f);
        Rgb tau, ins;
        cumulative(c, vol, 0.5f, 0.5f, 15.0f, tau, ins);   // (the composite's own values at that depth)
        NEAR(m.T.r, std::exp2(-tau.r), 0.06);
        NEAR(m.S.r, ins.r, 0.12);
        NEAR(m.T.r, T_slab, 0.06);
        NEAR(m.S.r, S_slab, 0.12);
        CHECK(m.gathered_stale.r < 1e-4f && m.steps_fresh > 0);   // (what is gathered is from this frame's cells: the cells nearer than the near plane hold nothing)
        // (colour = scene * T + S: the composite's formula on both sides of the same segment)
        const Rgb scene{1.0f, 0.5f, 0.25f};
        const Rgb a = composite(scene, tau, ins), b = composite(scene, Rgb{static_cast<float>(-std::log2(m.T.r)), static_cast<float>(-std::log2(m.T.g)), static_cast<float>(-std::log2(m.T.b))}, m.S);
        NEAR(a.r, b.r, 0.05);
    }
    // B. a ray beside the slab
    {
        const float from[3] = {4, 0, 6}, dir[3] = {0, 0, 1};
        const March m = march(st, eye, from, dir, 12.0f, 32, 0.5f, 200.0f);
        CHECK(m.S.r < 1e-3f && std::fabs(m.T.r - 1.0f) < 1e-3f);
    }
    // C. a ray across the slab from a surface below it (not a view ray)
    const float across_from[3] = {0, -3, 10}, up_dir[3] = {0, 1, 0};
    {
        const March m = march(st, eye, across_from, up_dir, 6.0f, 48, 0.5f, 200.0f);
        NEAR(m.T.r, T_slab, 0.12);
        NEAR(m.S.r, S_slab, 0.15);
        // (a ray along a view ray's own direction gives the eye's answer too: the same segment from the other end gathers the same, T is symmetric)
        const float back_from[3] = {0, 0, 15}, back_dir[3] = {0, 0, -1};
        const March r = march(st, eye, back_from, back_dir, 15.0f, 64, 0.5f, 200.0f);
        NEAR(r.T.r, T_slab, 0.06);
    }
    // D. the camera turned away: the store keeps what it had
    {
        Camera away = cam;
        away.fwd[2] = -1, away.right[0] = -1;
        const Volumes empty = make_volumes(c, away);   // (the volumes of the turned camera: the slab is behind it, they hold nothing there)
        const FillCounts n = fill(st, c, empty, away, false);
        CHECK(n.kept > 1000);
        const March m = march(st, eye, across_from, up_dir, 6.0f, 48, 0.5f, 200.0f);
        NEAR(m.S.r, S_slab, 0.15);
        CHECK(m.steps_stale > 0);
        // volstore=0: nothing is kept
        Store off;
        fill(off, c, vol, cam, true, false);
        fill(off, c, empty, away, false, false);
        const March z = march(off, eye, across_from, up_dir, 6.0f, 48, 0.5f, 200.0f);
        CHECK(z.S.r < 1e-4f);
    }
    // E. a camera far away: the slab is outside every level
    {
        Camera far_cam = cam;
        far_cam.eye[0] = 600;
        const float far_eye[3] = {600, 0, 0};
        const FillCounts n = fill(st, c, vol, far_cam, false);
        CHECK(n.changed_hands > 0);
        const March m = march(st, far_eye, across_from, up_dir, 6.0f, 48, 0.5f, 200.0f);
        CHECK(m.steps_outside == 48 && m.S.r == 0.0f);
    }
    // G. the march's cost: the steps a segment is worth (one for two cells of the finest level, at most volsteps, half of that at full size)
    {
        CHECK(march_steps(0.2f, 0.5f, 5, 4) == 1 && march_steps(1.0f, 0.5f, 5, 4) == 1 && march_steps(3.0f, 0.5f, 5, 4) == 3 && march_steps(10.0f, 0.5f, 5, 4) == 5 && march_steps(10.0f, 0.5f, 16, 2) == 10 && march_steps(100.0f, 0.5f, 16, 4) == 16);
        CHECK(march_steps(10.0f, 0.5f, 5, 1) == 3 && march_steps(0.2f, 0.5f, 5, 1) == 1 && march_steps(100.0f, 0.5f, 16, 1) == 8);   // (at full size half, rounded up, never under 1)
        for (float len = 0.1f; len < 300; len *= 1.7f)
            for (int s = 1; s <= 16; s++)
                for (int sc : {1, 2, 4}) {
                    const int n = march_steps(len, 0.5f, s, sc);
                    CHECK(n >= 1 && n <= s);
                    if (sc == 1) CHECK(n <= (s + 1) / 2);
                }
        CHECK(kEscapeCap == 96.0f);
        // (the cap holds an escaping ray's march: a ray of 500 m takes the same steps as one of 96)
        const float dir[3] = {0, 0, 1};
        const March a = march(st, eye, eye, dir, 500.0f, march_steps(96.0f, 0.5f, 5, 4), 0.5f, kEscapeCap), b = march(st, eye, eye, dir, 96.0f, march_steps(96.0f, 0.5f, 5, 4), 0.5f, kEscapeCap);
        CHECK(std::fabs(a.S.r - b.S.r) < 1e-6f);
    }
    // F. the slice mapping
    {
        CHECK(std::fabs(slice_of(c, 1.0f)) < 1e-3f && std::fabs(slice_of(c, 200.0f) - 1.0f) < 1e-5f);
        float prev = -1;
        for (float d = 1; d <= 200; d *= 1.3f) {
            const float s = slice_of(c, d);
            CHECK(s > prev);
            prev = s;
            NEAR(depth_of(c, s), d, 1e-3);
        }
        Block e = c;
        e.exponent = 0.6682f;   // (the Deku Tree's at the start of its blend: it moved to 1)
        for (float d = 1.5f; d <= 150; d *= 2.1f) NEAR(depth_of(e, slice_of(e, d)), d, 1e-3);
        CHECK(slice_of(e, 10.0f) != slice_of(c, 10.0f));
    }
    // H. the calibration: a store with a wrong unit (a factor of 16 too low), and one whose error grows with depth
    {
        const float dir[3] = {0, 0, 1};
        const float depths[6] = {9.5f, 11.0f, 13.0f, 16.0f, 24.0f, 40.0f};
        Store fresh;   // (the earlier blocks moved and emptied st)
        fill(fresh, c, vol, cam, true);
        Store wrong = fresh;
        for (Texel& t : wrong.texels) t.iota = t.iota * (1.0f / 16.0f);   // (the unit off by 16)
        const auto frame = [&](Cal& cal, bool on, const Store& store, double depth_error, uint32_t salt) {
            CalSums s;
            const float f_use = on && cal.trusted ? cal.f : 1.0f;
            for (uint32_t i = 0; i < 480; i++) {
                const float d = depths[i % 6];
                Rgb tau, ins;
                cumulative(c, vol, 0.5f, 0.5f, d, tau, ins);
                const March m = march(store, eye, eye, dir, d, 64, 0.5f, 200.0f);
                const double noise = 1.0 + 0.1 * (static_cast<double>((i * 2654435761u + salt * 97u) % 1000u) / 500.0 - 1.0);
                cal_add(s, d, mean(ins), static_cast<float>(mean(m.S) * f_use * noise * (1.0 + depth_error * (d / 40.0))));
            }
            cal_update(cal, on, s);
        };
        Cal cal;
        for (uint32_t i = 0; i < 80; i++) frame(cal, true, wrong, 0.0, i);
        NEAR(cal.f, 16.0, 0.15);   // (the factor recovered, within the march's own error against the composite)
        CHECK(cal.trusted && !cal.bounded && cal.trend < kCalMaxTrend && cal.spread < kCalMaxSpread);
        NEAR(cal.raw, 1.0 / 16.0, 0.15);   // (the ratio it reports is the store's own, with no factor: 1/16)
        // (the same store through the right unit reads 1 and f stays 1)
        Cal good;
        for (uint32_t i = 0; i < 80; i++) frame(good, true, fresh, 0.0, i);
        NEAR(good.f, 1.0, 0.15);
        CHECK(good.trusted);
        // (off: the factor is measured and reported but not applied: the ratio reads the store's own)
        Cal off;
        for (uint32_t i = 0; i < 40; i++) frame(off, false, wrong, 0.0, i);
        NEAR(off.raw, 1.0 / 16.0, 0.15);
        // (a depth-dependent error: the bands' ratios differ, the trend is flagged and nothing is applied: f_use is 1 where the state is not trusted)
        Cal bent;
        for (uint32_t i = 0; i < 80; i++) frame(bent, true, wrong, 3.0, i);
        CHECK(!bent.trusted && bent.trend > kCalMaxTrend);
        // (too few pixels: held; a factor beyond the bound is bounded and said)
        Cal held = cal;
        CalSums few;
        cal_add(few, 10.0f, 1.0f, 1.0f);
        cal_update(held, true, few);
        CHECK(held.f == cal.f && held.trusted == cal.trusted);
        Store worse = fresh;
        for (Texel& t : worse.texels) t.iota = t.iota * (1.0f / 4096.0f);
        Cal far;
        for (uint32_t i = 0; i < 5; i++) frame(far, true, worse, 0.0, i);
        CHECK(far.bounded && far.f <= kCalBound * 1.001f);
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "vol.cpp", Path(tmp) / "vol.exe"
        src.write_text(DRIVER, encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/vk"), str(src), "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            print("FAIL: the volume math did not build:\n" + r.stderr[-3000:])
            return 1
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print(r.stdout.strip())
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
