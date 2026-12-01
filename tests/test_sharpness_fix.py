"""The sharpness fix's three corrections are in the source as expected.

The sharpness slider had no effect for DLSS/XeSS/Off, and FSR3/FSR4 lacked
sharpening. The fix (PR #2940) made four changes, and this test checks the
three that source-level inspection can verify:

1. fg_scale.comp's sharpen() clamps its result to [0,1] (no clipping on
   isolated bright/dark pixels).
2. vk_fsr3.cpp's RCAS strength maps the slider linearly from zero (not
   exp2, which jumped to ~50% at 1%).
3. vk_framegen.cpp skips the window-pass sharpen when FSR3/FSR4 already
   sharpened the scene (no double sharpening).

python -I -B tests/test_sharpness_fix.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def check_fg_scale_clamp():
    comp = (ROOT / "gpu" / "vk" / "shaders" / "fg_scale.comp").read_text(encoding="utf-8")
    fn = re.search(r"vec3 sharpen\(.*?\{(.*?)\}", comp, re.S)
    if not fn:
        sys.exit("FAIL: sharpen() not found in fg_scale.comp")
    if "clamp(sharp, 0.0, 1.0)" not in fn.group(1) and "clamp(sharp, vec3(0.0), vec3(1.0))" not in fn.group(1):
        sys.exit("FAIL: sharpen() does not clamp its result to [0,1] (no clipping protection)")
    print("PASS: fg_scale.comp sharpen() clamps its result to [0,1]")


def check_fsr3_rcas_linear():
    src = (ROOT / "gpu" / "vk" / "vk_fsr3.cpp").read_text(encoding="utf-8")
    m = re.search(r"if \(opts\.sharpness > 0\)\s*\{(.*?)\}", src, re.S)
    if not m:
        sys.exit("FAIL: FSR3 RCAS sharpness block not found")
    block = m.group(1)
    if "exp2" in block:
        sys.exit("FAIL: FSR3 RCAS uses exp2 (jumps to ~50% at 1%); should be linear")
    if "opts.sharpness / 100.0f" not in block:
        sys.exit("FAIL: FSR3 RCAS does not map sharpness linearly from zero")
    print("PASS: FSR3 RCAS strength maps the slider linearly from zero")


def check_no_double_sharpen():
    src = (ROOT / "gpu" / "vk" / "vk_framegen.cpp").read_text(encoding="utf-8")
    if "fsr_scene_sharp" not in src:
        sys.exit("FAIL: vk_framegen.cpp does not skip window sharpen for FSR3/FSR4 (double sharpening)")
    m = re.search(r"fsr_scene_sharp.*?pc\{.*?sharp.*?\}", src, re.S)
    if not m:
        sys.exit("FAIL: fsr_scene_sharp does not affect pc.sharp")
    print("PASS: vk_framegen.cpp skips window sharpen when FSR3/FSR4 sharpen the scene")


def main():
    check_fg_scale_clamp()
    check_fsr3_rcas_linear()
    check_no_double_sharpen()
    print("PASS: all three sharpness-fix corrections are in the source")


if __name__ == "__main__":
    main()