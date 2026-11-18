"""The reflection views, the border of the reflecting surface and the weight measure (rt_refl_buf_view.comp, rt_refl_buf_lookup.frag, rt_refl_buf_trace.comp, rt_refl_buf_weight.comp, vk_rt_refl_buf.cpp).

  - view=reflhit's panels: the picture's share is set BEFORE the branch that a picture hit never enters (it showed three black panels: the share was only set where the lit hit was); the right panel is blue where
    the ray met nothing; the left panel shows the picture's colour for a picture hit and the hit's albedo for a lit one;
  - view=reflection: a request whose ray met nothing shows the sky the mode uses for an escaping ray (rt_pt.comp sky_radiance: the same words, the direction from the request's octahedral vector): the model below
    runs the octahedral round trip and the sky's decode on the CPU;
  - the border: a model of the lookup's fallback (the nearest request on the plane within eight texels, a share that fades with the distance) on a request region that slides one texel a frame: with the
    fallback no pixel of the region's moving edge is left to the game's own lookup (without it, the pixels the region moved into were);
  - the weight measure's counters are told.

python -I -B tests/test_rt_refl_views.py
"""
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
bad = []


def need(ok, why):
    if not ok:
        bad.append(why)


def read(p):
    return Path(p).read_text(encoding="utf-8")


def oct_encode(v):
    s = abs(v[0]) + abs(v[1]) + abs(v[2])
    x, y, z = v[0] / s, v[1] / s, v[2] / s
    if z < 0:
        x, y = (1 - abs(y)) * (1 if x >= 0 else -1), (1 - abs(x)) * (1 if y >= 0 else -1)
    return x, y


def oct_decode(e):
    x, y = e
    z = 1 - abs(x) - abs(y)
    if z < 0:
        x, y = (1 - abs(y)) * (1 if x >= 0 else -1), (1 - abs(x)) * (1 if y >= 0 else -1)
    n = math.sqrt(x * x + y * y + z * z)
    return x / n, y / n, z / n


def main():
    trace = read(VK / "shaders" / "rt_refl_buf_trace.comp")
    view = read(VK / "shaders" / "rt_refl_buf_view.comp")
    look = read(VK / "shaders" / "rt_refl_buf_lookup.frag")
    pt = read(VK / "shaders" / "rt_pt.comp")
    host = read(VK / "vk_rt_refl_buf.cpp")
    policy = read(VK / "rt_refl_buf_policy.h")
    # reflhit
    i_seen = trace.index("g_dbg_seen = seen.a")
    i_branch = trace.index("    if (seen.a < 1.0) {", i_seen)
    need(i_seen < i_branch and trace.count("g_dbg_seen = seen.a") == 1, "view=reflhit: the picture's share is set before the branch, once")
    need("kind == 0 ? vec3(0.0, 0.0, 1.0) : vec3(g_dbg_seen)" in trace and "g_dbg_albedo = seen.a > 0.5 ? seen.rgb : vec3(0.0)" in trace and "g_dbg_albedo = albedo;" in trace, "view=reflhit: the panels' contents")
    # reflection: the sky
    need("vec3(dir.x, dir.y, -dir.z), pc.decode.z)" in view and "t.rgb * pow(abs(t.a), pc.decode.y) * pc.decode.x * pc.sky_col.w" in view and "vec3(dir.x, dir.y, -dir.z), pt.decode.z)" in pt and "t.rgb * pow(abs(t.a), pt.decode.y) * pt.decode.x * pt.sky_col.w" in pt, "view=reflection: the sky's words are the mode's own (sky_radiance)")
    need("b2.y > 0.0 && !(b.a > 0.0) && dot(c, c) == 0.0) c = sky_radiance(oct_decode(b2.zw))" in view and "vec3 oct_decode(vec2 e) {" in view, "view=reflection: a request that met nothing shows the sky")
    for v in ((0.3, 0.5, 0.8), (-0.7, 0.2, -0.4), (0.0, -1.0, 0.0), (0.1, 0.1, -0.99)):
        n = math.sqrt(sum(c * c for c in v))
        u = tuple(c / n for c in v)
        r = oct_decode(oct_encode(u))
        need(all(abs(a - b) < 1e-5 for a, b in zip(u, r)), "the octahedral round trip: " + str(v))
    need("path::sky_for_views(&cube, decode, sky, &has_cube)" in host and "bool sky_for_views(" in read(VK / "vk_rt_path.cpp"), "the view asks the mode's pass for its sky")
    # the border: the lookup's fallback on a sliding region (a model of its rules)
    need("outcome == kOutNoRequest || outcome == kOutDepth" in look and "for (int ring = 1; ring <= 4 && best_e <= 0.0; ring++)" in look and "const int rr = 2 * ring;" in look and "(1.0 - 0.2 * float(ring - 1))" in look and "outcome = kOutSearched;" in look, "the lookup's fallback for a pixel with no request of its own")
    W, H = 64, 16

    def run(fallback, shift_per_frame=1, frames=12):
        left = 50
        orphans = 0
        for f in range(frames):
            prev_left = left
            left -= shift_per_frame                      # (the region of the reflecting surface grows one texel a frame into the picture: the camera's move)
            for y in range(H):
                for x in range(left, W):                  # (the pixels that are the surface this frame)
                    valid_own = x >= prev_left            # (their texel held a request a frame ago)
                    if valid_own:
                        continue
                    got = False
                    if fallback:
                        for ring in range(1, 5):
                            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (-1, 1), (1, -1), (-1, -1)):
                                tx, ty = x + dx * 2 * ring, y + dy * 2 * ring
                                if 0 <= tx < W and 0 <= ty < H and tx >= prev_left:
                                    got = True
                                    break
                            if got:
                                break
                    if not got:
                        orphans += 1
        return orphans
    need(run(False) > 0, "without the fallback the pixels the region moved into have no request (the model has an edge)")
    need(run(True) == 0, "with the fallback no pixel of the moving edge is left to the game's own lookup (up to a move of one texel a frame)")
    need(run(True, shift_per_frame=6, frames=7) == 0, "... nor at six texels a frame (within the eight texels the fallback looks)")
    # the weight measure
    need("kCntWeight = 40" in policy and "kCntWords = 48" in policy and "what the surfaces make of the reflection" in policy and "measure_weight(cmd, scene, k.width, k.height)" in read(VK / "vk_rt_refl.cpp"), "the weight measure's counters and status")
    need("counts.c[40]" in read(VK / "shaders" / "rt_refl_buf_weight.comp") and "rt_refl_buf_weight_comp" in read(VK / "shaders" / "rt_refl_buf_build.sh"), "the weight pass and its build line")
    if bad:
        for b in bad:
            print("FAIL: " + b)
        return 1
    print("ok: test_rt_refl_views")
    return 0


if __name__ == "__main__":
    sys.exit(main())
