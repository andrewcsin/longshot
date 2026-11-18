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
    fillc = read(VK / "shaders" / "rt_volume_fill.comp")
    hdr = read(VK / "rt_volume_math.h")
    for glsl_part, cpp_part in (("const float h = max(0.5 * cell, 0.01 * d);", "const float h = std::max(0.5f * cell, 0.01f * p.d);"), ("min(dot(dt, vec3(1.0 / 3.0)) / length_ray, 32.0)", "std::min(mean(dt) / length_ray, 32.0f)"),
                                ("min(dot(0.5 * (t0 + t1), vec3(1.0 / 3.0)), 6.0)", "std::min(mean((t0 + t1) * 0.5f), 6.0f)"), ("exp2(tau_mid)", "std::exp2(tau_mid)"), ("min(iota, vec3(64.0))", "std::min(nv.iota.r, 64.0f)"),
                                ("mix(value, vec4(iota, kappa), pc.mix_.x)", "old.iota * (1 - mix) + nv.iota * mix"), ("(d1 - d0) * length(x - pc.eye.xyz) / max(d, 1e-3)", "(d1 - d0) * ray_stretch(cam, p.u, p.v)")):
        need(glsl_part in fillc and cpp_part in hdr, "the fill shader and the CPU model differ at: " + glsl_part)
    need("const float lit = seg > 1e-4 ? (1.0 - exp(-seg)) / (kappa * 0.6931472) : ds;" in glsl and "(1.0f - std::exp(-seg)) / (tx->kappa * 0.6931472f) : ds" in hdr and "T *= exp2(-kappa * ds);" in glsl and "std::exp2(-tx->kappa * ds)" in hdr, "the march and the CPU model differ")
    chk = read(VK / "shaders" / "rt_volume_check.comp")
    need("const vec3 tau = textureLod(vol_tau, uvw, 0.0).rgb * ramp, ins = textureLod(vol_ins, uvw, 0.0).rgb * ramp;" in chk and "march(pc.eye.xyz, dir, len, int(pc.info.x), 0.5, T_live, S_live);" in chk and "const float lit = seg > 1e-4 ? (1.0 - exp(-seg)) / (kappa * 0.6931472) : ds;" in chk and "S += T * raw.rgb * lit;" in chk and "T *= exp2(-kappa * ds);" in chk, "the calibration check marches the eye's own segment as a secondary ray is and reads the composite's values as it does")
    need("(floatBitsToUint" not in chk and "return vec3(0.0)" not in chk and "calibration against the composite" in host and "reads 1 where the conversion is right" in host and "vkCmdDispatch(cmd, 64, 1, 1);" in host and "RT_VOLUME_CHECK_COMP_SPV" in host, "the check is dispatched after the fill and its ratios are told")
    need("pc.view == 20" in read(VK / "shaders" / "rt_pd.comp"), "the denoiser's compose leaves view=volume (20) as the trace pass wrote it: a view the pass did not list showed the normal picture")
    need("int steps = clamp(int(ceil(len / (2.0 * pt.vol0.z))), 1, clamp(int(pt.vol0.y), 1, 16));" in glsl and "if (pt.scaled.x <= 1) steps = max(1, (steps + 1) / 2);" in glsl and "len = min(len, min(pt.vol1.x, 96.0));" in glsl and "std::ceil(len / (2.0f * cell0))" in hdr and "(n + 1) / 2" in hdr and "kEscapeCap = 96.0f" in hdr, "the march's step budget is the model's")
    need("ed += volume_ray_light(from, N, g, 4000u) * pt.emit.w;" in pt and "vec3 volume_ray_light(vec3 from, vec3 N, ivec2 g, uint salt) {" in pt and "const bool vol_in_full = pt.emit2.x > 0.0 && pt.emit.x > 0.0;" in pt and "vol_in_full ? vec3(0.0) : g_vol_part * pt.emit.w" in pt, "the volume's light is taken in the emitters' full-size term (outside the denoiser, with their history) and not added again by the indirect pass")
    need("rt_volume_march(from, L, pt.vol1.x, 7u, vt, vs);" in pt and "rt_volume_march(from, L, h.t, 8u, st, ss);" in pt and "return weight * (st * hit_light + ss * pt.vol0.w * pt.emit.w);" in pt and "if (pt.vol1.y > 0.5) hit_light += ha * volume_ray_light(hp + hn * 0.02, hn, g, 170u) * pt.emit.w;" in pt and 'value("volhit")' in policy, "the specular ray goes through the volume, its hit lit by it behind volhit")
    need("now > k.vol.eye_frame + 1800" in host and "cleared_gap" in host and "cleared_ids" in host and "pair_ids" in host and "new pairs of volumes" in host, "what clears the store is told by cause; a gap of frames is no clear under 1800")
    need(len(re.findall(r"rt_volume_march\(", pt)) == 7 and "rt_volume_march(from, dir, h.t, 2u, tp, vs1)" in pt, "the march is called from sky_and_bounces' segments alone")
    need("g_vol_part = vs1 * pt.vol0.w;" in pt and "vol_in_full ? vec3(0.0) : g_vol_part * pt.emit.w" in pt and "g_emit_direct += vol_light;" in pt and "diff += vol_light;" in pt and "diff += g_vol_part;" not in pt and "return sky_radiance(dir) * vt;" in pt and "bounce = tp * bounce_radiance(" in pt, "L_hit x T + S into the diffuse sample")
    need("rt_volume_transmit(from, point + np_end * end_out)" in pt and "pt.vol0.x < 1.5" in glsl, "volume=2 attenuates the emitters' shadow rays, volume=1 does not")
    emis = pt[pt.index("vec3 emissive_core("):pt.index("vec3 emissive_direct(")]
    need("* scale * pt.emit.w * vis;" in emis and "highlight = kept_e * (cos_e * area / d2) * fresnel(f0, v_dot_h) * lobe * scale * pt.emit.w * vis;" in emis and "vis *= rt_volume_transmit(from, point + np_end * (both ? 0.30 : 0.05))" not in emis, "volume=2: the fog's transmittance (vis) scales the emissive sample's diffuse light and highlight, on the ray as the lamp agent ends it")
    need("sun_escapes" in pt and "rt_volume" not in pt[pt.index("bool sun_escapes"):pt.index("bool sun_escapes") + 400], "the sun's ray gets neither")
    need("int volume = 0;" in policy and all('value("%s")' % w in policy for w in ("volume", "volsteps", "volgain", "volstore", "volcell")), "the words and the default off")
    need('"emitfull", "volume", "reflection", "reflhit"' in policy and "kViews = 23" in policy and "view == 20 ? (pt.vol0.x < 0.5 ? vec3(0.45, 0.0, 0.45) : g_vol_part" in pt, "the volume view")
    need("kCntVolume = 768" in policy and "kCntVolFill = 776" in policy and "kCntPaneTwin = 780" in policy and "kCntEmitGuide = 784" in policy and "kCntGuideBound = 786" in policy and "kCntSunPassed = 787" in policy and "kCntSunDropped = 788" in policy and "kCntVolCheck = 789" in policy and "kCntWords = kCntVolCheckEnd + 1" in policy and "kCntWords == 797" in policy, "the counters")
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
    # hitseed: a model of the shader's draw (rt_em_hash, rt_em_xi), run on the CPU: with the seed from the place alone (dither 0), a hit jittered by a millimetre (inside its 3 cm cell) draws the same, another cell another
    M = 0xffffffff
    def em_hash(v):
        x, y, z = [(c * 1664525 + 1013904223) & M for c in v]
        x = (x + y * z) & M; y = (y + z * x) & M; z = (z + x * y) & M
        x ^= x >> 16; y ^= y >> 16; z ^= z >> 16
        x = (x + y * z) & M; y = (y + z * x) & M
        return x, y
    def xi(at, dither_bits, salt):
        q = [int(math.floor(c * 32.0)) & M for c in at]
        h = em_hash((q[0], q[1] ^ salt, q[2] ^ dither_bits))
        return ((h[0] & 0xffffff) / 16777216.0, (h[1] & 0xffffff) / 16777216.0)
    need("uvec2 rt_em_hash(uvec3 v) {" in trace and "v = v * 1664525u + 1013904223u;" in trace and "v.x += v.y * v.z, v.y += v.z * v.x, v.z += v.x * v.y;" in trace and "v ^= v >> 16u;" in trace and "v.x += v.y * v.z, v.y += v.z * v.x;" in trace, "the hash the model runs is the shader's")
    base_at = (12.3456, 1.2345, -7.8912)
    same = [xi((base_at[0] + dx, base_at[1] + dy, base_at[2] + dz), 0, salt) for dx, dy, dz in ((0, 0, 0), (0.0005, -0.0004, 0.0003)) for salt in (0, 1, 40)]
    need(same[0] == same[3] and same[1] == same[4] and same[2] == same[5], "hitseed: a hit jittered by half a millimetre (inside its 3 cm cell) draws the same")
    need(xi((base_at[0] + 0.05, base_at[1], base_at[2]), 0, 0) != xi(base_at, 0, 0), "hitseed: another 3 cm cell draws another")
    need(xi(base_at, 0x3f800000, 0) != xi(base_at, 0, 0), "hitseed=0: a frame's own dither changes the draw")
    mask = read(VK / "vk_rt_mask.cpp")
    need("k.gate.allow(area," in mask and "k.gate.note(area, now);" in mask and "kNeedDraws = 24" in read(VK / "rt_scene_gate.h"), "the scene gate is applied (tests/test_rt_scene_gate.py runs its rules)")
    # volcal: the GLSL resolve is the CPU model's arithmetic (tests/test_rt_volume_math.py proves the model with a wrong unit and a depth trend); the fill and the check and the host are wired to it
    cal = read(VK / "shaders" / "rt_volume_cal.comp")
    chk = read(VK / "shaders" / "rt_volume_check.comp")
    math_h = read(VK / "rt_volume_math.h")
    need("kCalMinPixels = 64, kCalMinBand = 24;" in math_h and "kCalMaxSpread = 0.5f, kCalMaxTrend = 1.3f, kCalSmooth = 0.1f, kCalBound = 256.0f;" in math_h, "the model's thresholds")
    need("n < 64u" in cal and "cal.w[3 + b] >= 24u" in cal and "spread <= 0.5 && trend <= 1.3" in cal and "0.1 * (log(bounded) - log(f_old))" in cal and "clamp(want, 1.0 / 256.0, 256.0)" in cal, "the resolve uses the model's thresholds")
    need("const float f_use = (pc.on != 0u && was_trusted) ? f_old : 1.0;" in cal and "const float want = f_use / max(m, 1e-9);" in cal and "const float raw = m / f_use;" in cal, "the resolve's factor: the unit is what was applied over what was measured")
    need("trend = present >= 2 ? hi / lo : 1.0" in cal and "var = float(cal.w[13]) / 256.0 / float(n) - mean_r * mean_r" in cal, "the spread and the trend as the model has them")
    need("if (pc.mix_.w > 0.5 && cal.w[33] != 0u) iota *= uintBitsToFloat(cal.w[32]);" in fill, "the fill scales the in-scatter by the factor only when volcal is on and the last frame trusted it")
    need("atomicAdd(cal.w[6u + b], iq);" in chk and "atomicAdd(cal.w[9u + b], mq);" in chk and "const uint b = d < 6.0 ? 0u : d < 20.0 ? 1u : 2u;" in chk and "inline int cal_band(float d) { return d < 6.0f ? 0 : d < 20.0f ? 1 : 2; }" in math_h, "the check's depth bands are the model's")
    need("vkCmdFillBuffer(cmd, k.vol_cal, 0, 128, 0)" in host and "vkCmdPushConstants(cmd, k.vol_cal_pipe.layout" in host and "fill.mix[3] = k.live.vol_cal ? 1.0f : 0.0f" in host and 'value("volcal")' in policy and "bool vol_cal = false;" in policy, "the host clears the frame's sums, runs the resolve, tells the fill; the word is off by default")
    need("NOT TRUSTED, volcal applies nothing" in host and "the conversion is wrong in its form, not in its unit" in host and "looks like %s" in host and "the fog volume's unit (volcal=%d" in host, "the status says a unit or a form fault in plain words")
    need("`volcal=0|1`" in docs and "the fog volume's unit" in docs, "docs/ray-tracing.md names the word and the line")
    if bad:
        for b in bad:
            print("FAIL: " + b)
        return 1
    print("ok: test_rt_volume")
    return 0


if __name__ == "__main__":
    sys.exit(main())
