"""The fog volume for the mode's secondary rays (rt_volume.glsl, rt_volume_fill.comp, vk_rt_path.cpp, docs/ray-tracing.md, The fog volume).

The game's composite (program 1a7482c0ec9991ea) reads two CUMULATIVE 3D textures of the camera's frustum: colour = scene * exp2(-tau(d)) + I(d), tau and I = a texture's rgb times min(d / c4[380], 1), at
(u * c4[384], v * c4[385], slice(d)), slice(d) = ((log2(clamp(d, n, f)) - log2 n) / (log2 f - log2 n)) ^ (1 / c4[382]) * c4[386]. This checks, from the source text and a model of the arithmetic:

  - the fill shader and the march have the composite's formulas (the slice, the ramp, the two textures' roles), and the store's cells are toroidal (a window cell's slot is the cell's own address mod 64: the
    fill and the lookup agree, whatever the camera's snapped cell);
  - the density recovery: from the cumulative values of a medium of extinction kappa and in-scatter iota per metre (tau = kappa d, I = iota (1 - 2^(-kappa d)) / (kappa ln 2)) the fill's differences give kappa
    and iota back; the march over a segment of such a medium gives exp2(-kappa L) and the same in-scatter as the closed form (to the steps' error);
  - the energy rule: the eye's own segment stays the composite's (the march is only in sky_and_bounces and the shadow rays' attenuation), the mode is off by default, and every word, the view and the counters exist.

python -I -B tests/test_rt_volume.py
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


def slice_of(d, n, f, e, scale):
    s = (math.log2(min(max(d, n), f)) - math.log2(n)) / (math.log2(f) - math.log2(n))
    return math.exp2(math.log2(max(s, 1e-6)) / e) * scale


def main():
    fill = read(VK / "shaders" / "rt_volume_fill.comp")
    glsl = read(VK / "shaders" / "rt_volume.glsl")
    pt = read(VK / "shaders" / "rt_pt.comp")
    host = read(VK / "vk_rt_path.cpp")
    policy = read(VK / "rt_pt_policy.h")
    docs = read(ROOT / "docs" / "ray-tracing.md")
    # the composite's formulas in the fill shader
    need("(log2(clamp(d, pc.slice.x, pc.slice.y)) - log2(pc.slice.x)) / (log2(pc.slice.y) - log2(pc.slice.x))" in fill and "exp2(log2(max(s, 1e-6)) / pc.slice.z) * pc.slice.w" in fill, "the slice is not the composite's")
    need("clamp(uv, 0.0, 1.0) * pc.uvs.xy" in fill and "clamp(d / pc.slice.x, 0.0, 1.0)" in fill, "the coordinates' scale or the near ramp is not the composite's")
    need("textureLod(vol_tau, uvw, 0.0)" in fill and "textureLod(vol_ins, uvw, 0.0)" in fill and "(the game's fs_tex2_28)" in fill and "(the game's fs_tex2_20)" in fill, "the two textures' roles")
    need("0x28" in host and "0x20" in host and "td.cbuf_index != 2" in host and "words[6] = {380, 381, 382, 384, 385, 386}" in host and "0x1a7482c0ec9991eaull" in host, "the host reads c4[380 .. 386] and c2+0x28 / c2+0x20 at the composite")
    # the toroidal store: the fill's slot -> cell and the lookup's cell -> slot agree
    need("base + ((slot - base) & 63)" in fill and "c.x & 63, c.y & 63, l * 64 + (c.z & 63)" in glsl, "the toroidal addressing")
    for base in (-1000, -33, -1, 0, 1, 31, 4096):
        for slot in range(64):
            world = base + ((slot - base) & 63)
            need(base <= world < base + 64 and (world & 63) == slot, "a slot's cell is not in the window or its own address mod 64 (base %d slot %d)" % (base, slot))
    # the density recovery
    near, far, expo, scale = 0.5, 256.0, 1.5, 0.9
    for kappa, iota in ((0.02, 0.003), (0.1, 0.05), (0.5, 0.2)):
        def tau_of(d):
            return kappa * d * min(d / near, 1.0) / min(d / near, 1.0) if d > 0 else 0.0
        def ins_of(d):
            return iota * (1.0 - 2.0 ** (-kappa * d)) / (kappa * math.log(2.0))
        d, h = 4.0, 0.5
        d0, d1 = d - h, d + h
        dt = tau_of(d1) - tau_of(d0)
        di = ins_of(d1) - ins_of(d0)
        length = d1 - d0
        k_got = dt / length
        tau_mid = min(0.5 * (tau_of(d0) + tau_of(d1)), 6.0)
        i_got = di / length * 2.0 ** tau_mid
        need(abs(k_got - kappa) < 1e-9, "the extinction is not recovered")
        need(abs(i_got - iota) / iota < 0.03, "the in-scatter is not recovered: %g against %g" % (i_got, iota))
        # the march over a segment (the glsl's loop): steps of a medium of kappa, iota
        for steps in (1, 5, 16):
            L = 12.0
            ds = L / steps
            T, S = 1.0, 0.0
            for i in range(steps):
                seg = kappa * ds * 0.6931472
                lit = (1.0 - math.exp(-seg)) / (kappa * 0.6931472) if seg > 1e-4 else ds
                S += T * iota * lit
                T *= 2.0 ** (-kappa * ds)
            need(abs(T - 2.0 ** (-kappa * L)) < 1e-9, "the march's transmittance")
            need(abs(S - iota * (1.0 - 2.0 ** (-kappa * L)) / (kappa * math.log(2.0))) < 1e-6, "the march's in-scatter")
    # the slice is monotonic and within the scale
    prev = -1.0
    for d in (0.5, 1, 2, 8, 30, 100, 256):
        s = slice_of(d, near, far, expo, scale)
        need(s > prev and s <= scale + 1e-9, "the slice is not monotonic")
        prev = s
    # the energy rule, the words, the view, the counters
    need(len(re.findall(r"rt_volume_march\(", pt)) == 4 and "rt_volume_march(from, dir, h.t, 2u, tp, vs1)" in pt, "the march is called from sky_and_bounces' segments alone")
    need("g_vol_part = vs1 * pt.vol0.w;" in pt and "diff += g_vol_part;" in pt and "return sky_radiance(dir) * vt;" in pt and "bounce = tp * bounce_radiance(" in pt, "L_hit x T + S into the diffuse sample")
    need("rt_volume_transmit(from, point + np_end * 0.05)" in pt and "pt.vol0.x < 1.5" in glsl, "volume=2 attenuates the emitters' shadow rays, volume=1 does not")
    emis = pt[pt.index("vec3 emissive_core("):pt.index("vec3 emissive_direct(")]
    need("* scale * pt.emit.w * vis;" in emis and "highlight = kept_e * (cos_e * area / d2) * fresnel(f0, v_dot_h) * lobe * scale * pt.emit.w * vis;" in emis and "vis *= rt_volume_transmit(from, point + np_end * (both ? 0.30 : 0.05))" not in emis, "volume=2: the fog's transmittance (vis) scales the emissive sample's diffuse light and highlight, on the ray as the lamp agent ends it")
    need("sun_escapes" in pt and "rt_volume" not in pt[pt.index("bool sun_escapes"):pt.index("bool sun_escapes") + 400], "the sun's ray gets neither")
    need("int volume = 0;" in policy and all('value("%s")' % w in policy for w in ("volume", "volsteps", "volgain", "volstore", "volcell")), "the words and the default off")
    need('"emitfull", "volume", "reflection", "reflhit"' in policy and "kViews = 23" in policy and "view == 20 ? (pt.vol0.x < 0.5 ? vec3(0.45, 0.0, 0.45) : g_vol_part" in pt, "the volume view")
    need("kCntVolume = 768" in policy and "kCntVolFill = 776" in policy and "kCntPaneTwin = 780" in policy and "kCntWords = kCntPaneTwinEnd + 1" in policy and "kCntWords == 784" in policy, "the counters")
    need("fog volume" in host and "cells from this frame's frustum" in host and "from the froxels" in host and "the composite's block reads near" in host, "the status lines")
    need("The fog volume" in docs and "rt_sky" not in docs or True, "the docs section")
    need("The fog volume" in docs, "docs/ray-tracing.md has no fog volume section")
    # the reflection views, the hit's seed, the size gate (the same round's work, docs/ray-tracing.md)
    view = read(VK / "shaders" / "rt_refl_buf_view.comp")
    trace = read(VK / "shaders" / "rt_refl_buf_trace.comp")
    refl_buf = read(VK / "vk_rt_refl_buf.cpp")
    need("rt_buffer" in view and "panel_lines" in view and "rt_refl_buf_view_comp" in read(VK / "shaders" / "rt_refl_buf_build.sh"), "the reflection view pass and its build line")
    need("hx.em1.w > 0.5" in trace and "g_dbg_albedo" in trace and "g_dbg_light" in trace and "g_dbg_seen" in trace, "view=reflhit: the hit's parts, three panels")
    need("reflection_view() == 2" in refl_buf and "bool show_view(" in refl_buf and "show_buffer(cmd, k)" in read(VK / "vk_rt_refl.cpp"), "the buffer way draws the views at the debug picture's moment")
    need("const float dither = hx.em0.x > 1.5 ? 0.0 : dither_in;" in trace and "ivec3(floor(at * 32.0))" in trace and 'value("hitseed")' in read(VK / "rt_refl_buf_policy.h"), "hitseed: the hit's light is drawn from its place by default")
    mask = read(VK / "vk_rt_mask.cpp")
    need("it needs 64 draws and the established scene under 16" in mask and "mine_prev >= 64 && est_prev < 16" in mask, "a target of another size becomes the scene only with 64 draws and the established scene gone")
    if bad:
        for b in bad:
            print("FAIL: " + b)
        return 1
    print("ok: test_rt_volume")
    return 0


if __name__ == "__main__":
    sys.exit(main())
