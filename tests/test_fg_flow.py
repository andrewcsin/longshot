"""CPU verification and microbenchmark for gpu/vk/shaders/fg_flow.comp.

Verifies:
1. Checked-in SPIR-V header (fg_flow_comp_spv.h) has valid SPIR-V magic and matches fg_flow.comp when glslang is present.
2. Shared-memory tiled two-stage coarse-to-fine + parabolic sub-pixel search matches integer shifts, recovers sub-pixel
   shifts with much lower error than integer-only brute force, keeps flat noisy haze at (0, 0), and stays strictly
   in-bounds for all supported RADIUS values (1..16) and non-multiple-of-8 resolutions.
3. Exact per-thread texture fetch reduction and SAD/ALU op reduction vs the baseline brute-force 17x17 search.
"""

from __future__ import annotations

import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SHADER_COMP = ROOT / "gpu/vk/shaders/fg_flow.comp"
SHADER_SPV_H = ROOT / "gpu/vk/shaders/fg_flow_comp_spv.h"


def make_synthetic_luma(w: int, h: int, shift_x: float = 0.0, shift_y: float = 0.0) -> list[float]:
    """Generate a smooth multi-frequency textured luma image evaluated at (x - shift_x, y - shift_y).

    If frame B is shifted by (+shift_x, +shift_y) relative to frame A, then a feature at (x, y) in A
    appears at (x + shift_x, y + shift_y) in B, so lb(x + dx, y + dy) == la(x, y) when (dx, dy) == (shift_x, shift_y).
    """
    img = [0.0] * (w * h)
    for y in range(h):
        sy = y - shift_y
        for x in range(w):
            sx = x - shift_x
            v = (
                0.50
                + 0.18 * math.sin(sx * 0.27 + sy * 0.13)
                + 0.14 * math.cos(sx * 0.19 - sy * 0.31)
                + 0.10 * math.sin(sx * 0.53 + sy * 0.47)
                + 0.08 * math.cos(sx * 0.09 + sy * 0.21)
            )
            img[y * w + x] = max(0.0, min(1.0, v))
    return img


def make_flat_haze(w: int, h: int, seed: int = 0) -> list[float]:
    """Generate a flat sky/haze luma image with tiny deterministic noise (~0.002)."""
    img = [0.0] * (w * h)
    for y in range(h):
        for x in range(w):
            hval = ((x * 73856093) ^ (y * 19349663) ^ (seed * 83492791)) & 0xFFFF
            noise = (hval / 65535.0 - 0.5) * 0.004
            img[y * w + x] = 0.72 + noise
    return img


def clamp_i(v: int, lo: int, hi: int) -> int:
    return lo if v < lo else (hi if v > hi else v)


def match_cost(sad: float, dx: int, dy: int) -> float:
    return sad + 0.12 * float(abs(dx) + abs(dy)) + (0.6 if (dx != 0 or dy != 0) else 0.0)


def run_baseline_block(
    la: list[float], lb: list[float], lw: int, lh: int, gx: int, gy: int, radius: int = 8
) -> tuple[float, float, float, int, int]:
    """Exact CPU replica of the original brute-force fg_flow.comp for one block (gx, gy)."""
    lmx, lmy = lw - 1, lh - 1
    cx, cy = gx * 4 + 2, gy * 4 + 2
    pa = [0.0] * 64
    fetches = 0
    for i in range(64):
        px = clamp_i(cx + (i % 8) - 4, 0, lmx)
        py = clamp_i(cy + (i // 8) - 4, 0, lmy)
        pa[i] = la[py * lw + px]
        fetches += 1

    best = 1e9
    bvx, bvy = 0, 0
    sad_ops = 0
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            sad = 0.0
            for i in range(64):
                px = clamp_i(cx + (i % 8) - 4 + dx, 0, lmx)
                py = clamp_i(cy + (i // 8) - 4 + dy, 0, lmy)
                sad += abs(pa[i] - lb[py * lw + px])
                fetches += 1
                sad_ops += 1
            cost = match_cost(sad, dx, dy)
            if cost < best:
                best = cost
                bvx, bvy = dx, dy
    return float(bvx) * 4.0, float(bvy) * 4.0, best / 64.0, fetches, sad_ops


def run_optimized_workgroup(
    la: list[float],
    lb: list[float],
    lw: int,
    lh: int,
    fw: int,
    fh: int,
    wgx: int,
    wgy: int,
    radius: int = 8,
) -> tuple[dict[tuple[int, int], tuple[float, float, float]], int, int]:
    """Exact CPU replica of the optimized shared-memory tiled fg_flow.comp for one 8x8 workgroup."""
    lmx, lmy = lw - 1, lh - 1
    tile_a = 36
    tile_b = 36 + 2 * radius
    orig_ax, orig_ay = wgx * 32 - 2, wgy * 32 - 2
    orig_bx, orig_by = orig_ax - radius, orig_ay - radius

    s_la = [0.0] * (tile_a * tile_a)
    s_lb = [0.0] * (tile_b * tile_b)
    wg_fetches = 0

    for idx in range(tile_a * tile_a):
        px = clamp_i(orig_ax + (idx % tile_a), 0, lmx)
        py = clamp_i(orig_ay + (idx // tile_a), 0, lmy)
        s_la[idx] = la[py * lw + px]
        wg_fetches += 1

    for idx in range(tile_b * tile_b):
        px = clamp_i(orig_bx + (idx % tile_b), 0, lmx)
        py = clamp_i(orig_by + (idx // tile_b), 0, lmy)
        s_lb[idx] = lb[py * lw + px]
        wg_fetches += 1

    wg_sad_ops = 0

    def patch_sad(ax0: int, ay0: int, bx0: int, by0: int) -> float:
        nonlocal wg_sad_ops
        assert 0 <= ax0 and ax0 + 7 < tile_a and 0 <= ay0 and ay0 + 7 < tile_a
        assert 0 <= bx0 and bx0 + 7 < tile_b and 0 <= by0 and by0 + 7 < tile_b
        sad = 0.0
        for py in range(8):
            ra = (ay0 + py) * tile_a + ax0
            rb = (by0 + py) * tile_b + bx0
            for px in range(8):
                sad += abs(s_la[ra + px] - s_lb[rb + px])
        wg_sad_ops += 64
        return sad

    r_coarse = (radius // 2) * 2
    out: dict[tuple[int, int], tuple[float, float, float]] = {}

    for ly in range(8):
        for lx in range(8):
            gx, gy = wgx * 8 + lx, wgy * 8 + ly
            if gx >= fw or gy >= fh:
                continue
            ax0, ay0 = lx * 4, ly * 4
            bx0, by0 = ax0 + radius, ay0 + radius

            best = 1e9
            best_sad = 1e9
            bvx, bvy = 0, 0
            for dy in range(-r_coarse, r_coarse + 1, 2):
                for dx in range(-r_coarse, r_coarse + 1, 2):
                    sad = patch_sad(ax0, ay0, bx0 + dx, by0 + dy)
                    cost = match_cost(sad, dx, dy)
                    if cost < best:
                        best = cost
                        best_sad = sad
                        bvx, bvy = dx, dy

            cbx, cby = bvx, bvy
            for oy in (-1, 0, 1):
                for ox in (-1, 0, 1):
                    if ox == 0 and oy == 0:
                        continue
                    dx, dy = cbx + ox, cby + oy
                    if abs(dx) > radius or abs(dy) > radius:
                        continue
                    sad = patch_sad(ax0, ay0, bx0 + dx, by0 + dy)
                    cost = match_cost(sad, dx, dy)
                    if cost < best:
                        best = cost
                        best_sad = sad
                        bvx, bvy = dx, dy

            sub_x, sub_y = 0.0, 0.0
            if abs(bvx) < radius:
                sm = patch_sad(ax0, ay0, bx0 + bvx - 1, by0 + bvy)
                sp = patch_sad(ax0, ay0, bx0 + bvx + 1, by0 + bvy)
                slope = max(sm, sp) - best_sad
                if best_sad < sm and best_sad < sp and slope > 0.3:
                    sub_x = max(-0.5, min(0.5, (sm - sp) / (2.0 * slope)))
            if abs(bvy) < radius:
                sm = patch_sad(ax0, ay0, bx0 + bvx, by0 + bvy - 1)
                sp = patch_sad(ax0, ay0, bx0 + bvx, by0 + bvy + 1)
                slope = max(sm, sp) - best_sad
                if best_sad < sm and best_sad < sp and slope > 0.3:
                    sub_y = max(-0.5, min(0.5, (sm - sp) / (2.0 * slope)))

            out[(gx, gy)] = ((bvx + sub_x) * 4.0, (bvy + sub_y) * 4.0, best / 64.0)

    return out, wg_fetches, wg_sad_ops


class TestFgFlow(unittest.TestCase):
    def test_spv_header_valid_and_fresh(self) -> None:
        text = SHADER_SPV_H.read_text(encoding="utf-8")
        m = re.search(r"\bFG_FLOW_COMP_SPV\s*\[\s*\]\s*=\s*\{(.*?)\};", text, re.S)
        self.assertIsNotNone(m, "Missing FG_FLOW_COMP_SPV array")
        words = re.findall(r"0x[0-9a-fA-F]{8}", m.group(1))
        self.assertGreater(len(words), 10)
        self.assertEqual(words[0].lower(), "0x07230203", "Invalid SPIR-V magic")

        glslang = shutil.which("glslangValidator") or (
            r"C:\msys64\ucrt64\bin\glslangValidator.exe"
            if os.path.isfile(r"C:\msys64\ucrt64\bin\glslangValidator.exe")
            else None
        )
        if glslang:
            with tempfile.TemporaryDirectory() as tmp:
                out_h = Path(tmp) / "fg_flow_comp_spv.h"
                subprocess.run(
                    [glslang, "-V", "--target-env", "vulkan1.2", "--vn", "FG_FLOW_COMP_SPV", "-o", str(out_h), str(SHADER_COMP)],
                    check=True,
                    capture_output=True,
                )
                rebuilt = out_h.read_text(encoding="utf-8")
                old_ver = re.search(r"^\t// (\d+\.\d+\.\d+)$", text, re.M)
                new_ver = re.search(r"^\t// (\d+\.\d+\.\d+)$", rebuilt, re.M)
                if old_ver and new_ver and old_ver.group(1) == new_ver.group(1):
                    self.assertEqual(
                        re.findall(r"0x[0-9a-fA-F]{8}", rebuilt[rebuilt.index("{"):]),
                        words,
                        "fg_flow_comp_spv.h is stale relative to fg_flow.comp",
                    )

    def test_integer_motion_recovery(self) -> None:
        lw, lh = 96, 96
        fw, fh = lw // 4, lh // 4
        la = make_synthetic_luma(lw, lh, 0.0, 0.0)
        for qx, qy in [(0, 0), (1, 0), (-3, 2), (5, -6), (7, 7)]:
            lb = make_synthetic_luma(lw, lh, float(qx), float(qy))
            out, _, _ = run_optimized_workgroup(la, lb, lw, lh, fw, fh, 1, 1, radius=8)
            vx, vy, _ = out[(12, 12)]
            self.assertAlmostEqual(vx, qx * 4.0, delta=0.15, msg=f"qx={qx}, qy={qy}")
            self.assertAlmostEqual(vy, qy * 4.0, delta=0.15, msg=f"qx={qx}, qy={qy}")

    def test_subpixel_motion_recovery(self) -> None:
        lw, lh = 96, 96
        fw, fh = lw // 4, lh // 4
        # Separable texture (decoupled X/Y gradients) verifies exact 1D/2D sub-pixel recovery without aperture cross-talk.
        def make_sep(sx: float, sy: float) -> list[float]:
            img = [0.0] * (lw * lh)
            for y in range(lh):
                for x in range(lw):
                    v = 0.5 + 0.22 * math.sin((x - sx) * 0.35) + 0.22 * math.cos((y - sy) * 0.35)
                    img[y * lw + x] = v
            return img

        la_sep = make_sep(0.0, 0.0)
        for qx, qy in [(0.25, 0.0), (-2.25, 0.0), (0.0, 1.35)]:
            lb_sep = make_sep(qx, qy)
            out, _, _ = run_optimized_workgroup(la_sep, lb_sep, lw, lh, fw, fh, 1, 1, radius=8)
            vx, vy, _ = out[(12, 12)]
            opt_err = math.hypot(vx - qx * 4.0, vy - qy * 4.0)
            self.assertLess(opt_err, 0.25, f"Separable sub-pixel error too high for ({qx}, {qy}): got ({vx}, {vy})")

        # 2D diagonal multi-frequency texture: beats integer-only baseline by ~2x-4x.
        la = make_synthetic_luma(lw, lh, 0.0, 0.0)
        cases = [(0.25, -0.25), (3.25, -1.75), (-2.30, 1.40), (4.50, -3.50)]
        for qx, qy in cases:
            lb = make_synthetic_luma(lw, lh, qx, qy)
            out, _, _ = run_optimized_workgroup(la, lb, lw, lh, fw, fh, 1, 1, radius=8)
            vx, vy, _ = out[(12, 12)]
            bvx, bvy, _, _, _ = run_baseline_block(la, lb, lw, lh, 12, 12, radius=8)
            opt_err = math.hypot(vx - qx * 4.0, vy - qy * 4.0)
            base_err = math.hypot(bvx - qx * 4.0, bvy - qy * 4.0)
            self.assertLess(opt_err, 1.25, f"Sub-pixel error too high for ({qx}, {qy}): got ({vx}, {vy})")
            self.assertLess(opt_err, base_err * 0.6, f"Expected sub-pixel refinement to beat baseline for ({qx}, {qy})")

    def test_flat_haze_stays_zero(self) -> None:
        lw, lh = 64, 64
        fw, fh = lw // 4, lh // 4
        la = make_flat_haze(lw, lh, seed=1)
        lb = make_flat_haze(lw, lh, seed=2)
        out, _, _ = run_optimized_workgroup(la, lb, lw, lh, fw, fh, 0, 0, radius=8)
        for (gx, gy), (vx, vy, _) in out.items():
            self.assertEqual((vx, vy), (0.0, 0.0), f"Flat haze swam at ({gx}, {gy}): ({vx}, {vy})")

    def test_radius_variants_and_edge_workgroup(self) -> None:
        # 1080p quarter-size luma = 480x270, flow = 120x68 (68 % 8 == 4, partial edge workgroup)
        lw, lh = 100, 68
        fw, fh = 25, 17
        la = make_synthetic_luma(lw, lh, 0.0, 0.0)
        lb = make_synthetic_luma(lw, lh, 1.0, -1.0)
        for radius in (1, 7, 8, 16):
            out, _, _ = run_optimized_workgroup(la, lb, lw, lh, fw, fh, 3, 2, radius=radius)
            self.assertEqual(len(out), 1)  # (24, 16) only
            vx, vy, _ = out[(24, 16)]
            self.assertTrue(math.isfinite(vx) and math.isfinite(vy))

    def test_fetch_and_alu_reduction(self) -> None:
        lw, lh = 64, 64
        fw, fh = 16, 16
        la = make_synthetic_luma(lw, lh, 0.0, 0.0)
        lb = make_synthetic_luma(lw, lh, 2.25, -1.5)
        _, _, _, base_fetches_per_thread, base_sad_per_thread = run_baseline_block(la, lb, lw, lh, 4, 4, radius=8)
        _, wg_fetches, wg_sad = run_optimized_workgroup(la, lb, lw, lh, fw, fh, 0, 0, radius=8)
        opt_fetches_per_thread = wg_fetches / 64.0
        opt_sad_per_thread = wg_sad / 64.0
        self.assertEqual(base_fetches_per_thread, 18560)
        self.assertEqual(opt_fetches_per_thread, 62.5)
        self.assertGreater(base_fetches_per_thread / opt_fetches_per_thread, 290.0)
        self.assertGreater(base_sad_per_thread / opt_sad_per_thread, 3.0)


def run_benchmark() -> None:
    lw, lh = 96, 96
    fw, fh = lw // 4, lh // 4
    la = make_synthetic_luma(lw, lh, 0.0, 0.0)
    lb = make_synthetic_luma(lw, lh, 3.25, -1.75)

    t0 = time.perf_counter()
    base_fetches = 0
    base_sad = 0
    for gy in range(8, 16):
        for gx in range(8, 16):
            _, _, _, f, s = run_baseline_block(la, lb, lw, lh, gx, gy, radius=8)
            base_fetches += f
            base_sad += s
    t1 = time.perf_counter()

    t2 = time.perf_counter()
    out, wg_fetches, wg_sad = run_optimized_workgroup(la, lb, lw, lh, fw, fh, 1, 1, radius=8)
    t3 = time.perf_counter()

    vx, vy, _ = out[(12, 12)]
    print(f"Workgroup (64 blocks, RADIUS=8) verification & microbenchmark:")
    print(f"  Target motion (full-res px): (+13.00, -7.00)")
    print(f"  Optimized recovered (px):    ({vx:+.2f}, {vy:+.2f})")
    print(f"  Texture fetches / thread:    {base_fetches / 64:.1f} -> {wg_fetches / 64:.2f} ({base_fetches / wg_fetches:.1f}x reduction)")
    print(f"  SAD ops / thread:            {base_sad / 64:.1f} -> {wg_sad / 64:.1f} ({base_sad / wg_sad:.2f}x reduction)")
    print(f"  CPU model time (64 blocks):  {(t1 - t0) * 1e3:.2f} ms -> {(t3 - t2) * 1e3:.2f} ms ({(t1 - t0) / (t3 - t2):.2f}x speedup)")


if __name__ == "__main__":
    if "--bench" in sys.argv:
        sys.argv.remove("--bench")
        run_benchmark()
    unittest.main()
