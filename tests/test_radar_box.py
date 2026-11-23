"""The radar marks' wire boxes (gpu/vk/radar_box.h), no game: tests/radar_box_test.c is built with the header and
run (parsing of "[x0 y0 z0 x1 y1 z1]", the corners turned by the yaw, the near-plane clip). Also checks the host and the renderer still use it
the way the test does, and that the API version is 45 or later where boxes need it.

python -I -B tests/test_radar_box.py [--cc gcc] [--source-root OTHER_CHECKOUT]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        print("FAIL: " + what, file=sys.stderr)
        sys.exit(1)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    a = p.parse_args()
    src = a.source_root
    api = (src / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    radar = (src / "host/control_radar.inc").read_text(encoding="utf-8")
    menu = (src / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    ver = re.search(r"#define MKWVK_API_VERSION (\d+)", api)
    need(ver and int(ver.group(1)) >= 45, "MKWVK_API_VERSION is 45 or later (MkwVkRadarMark has has_box, bmin, bmax)")
    need("int has_box;" in api and "float bmin[3], bmax[3];" in api, "vk_api.h MkwVkRadarMark carries the box")
    need("mkwvk_box_parse(buf + used, m->bmin, m->bmax, &box_used)" in radar, "control_radar.inc parses the box with radar_box.h")
    need("k->has_box = 0" in radar, "control_radar.inc clears has_box on the live marks")
    need("mkwvk_box_corners(m.bmin, m.bmax," in menu and "mkwvk_box_clip_near(a3, b3," in menu, "vk_menu.cpp draw_labels3d draws through radar_box.h")
    with tempfile.TemporaryDirectory(prefix="rb-") as tmp:
        exe = os.path.join(tmp, "radar_box_test.exe" if os.name == "nt" else "radar_box_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(src / "gpu/vk"),
                        str(ROOT / "tests" / "radar_box_test.c"), "-o", exe, "-lm"], check=True)
        r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        print(r.stderr, end="", file=sys.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
