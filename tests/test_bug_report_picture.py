"""The bug report's picture keeps the screen's shape (#1133), game-free.

The report's picture (gpu/vk/vk_menu.cpp bug_report_picture, vk_replay.cpp shot_ask_next) was always 1280x720: a 3440x1440
screen's frame was squeezed into it, everything in it tall and thin, the HUD included, so the picture showed a distortion
the screen did not have. Its size is now the frame's shape as the screen shows it (the display aspect the window's present
bars by, host->aspect_ratio, else the frame's own), fitted into 1280x720: 1280x536 at 21:9, 1152x720 at 16:10, 1280x720 at
16:9, and from the headless frame (already 1280x720) at the game's own shape. The control bridge's shots keep their
size (1280x720, or RX_VK_SHOT_W x RX_VK_SHOT_H), as docs/control.md says.

vk_replay.cpp's shot asks (struct ShotAsk to frame_info, and shot_ask_next) are compiled with stand-ins for the blit, the
readback copy and the PNG writer, which note the size each is given (tests/bug_report_picture_test.cpp).

python -I -B tests/test_bug_report_picture.py [--cxx g++] --headers <Vulkan-Headers/include>
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
# (case, the display aspect host->aspect_ratio gives, the frame's size, the picture's size)
CASES = [
    ("report-21x9", "2.3889", 3440, 1440, "1280x536"),   # (the report's 3440x1440 screen)
    ("report-headless", "2.3889", 1280, 720, "1280x536"),   # (no window: the frame is already squeezed into the shot's size)
    ("report-16x10", "1.6", 1920, 1200, "1152x720"),
    ("report-16x9", "0", 2560, 1440, "1280x720"),   # (no display aspect: the frame's own)
    ("report-crop-21x9", "0", 2560, 1440, "1280x540", "0,180,2560,1080"),   # (no display aspect: the crop's shape)
    ("report-crop-16x9", "0", 3440, 1440, "1280x720", "440,0,2560,1440"),
    ("bridge-21x9", "2.3889", 3440, 1440, "1280x720"),   # (the control bridge's shot keeps its size)
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--headers", required=True)
    args = parser.parse_args()
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    production = between(replay, "struct ShotAsk {", "void frame_info(") + "\n" + block(replay, "int shot_ask_next(")
    fixture = (ROOT / "tests" / "bug_report_picture_test.cpp").read_text(encoding="utf-8")
    failed = []
    with tempfile.TemporaryDirectory(prefix="bug-report-picture-") as tmp:
        cpp, exe = Path(tmp) / "picture.cpp", Path(tmp) / ("picture.exe" if os.name == "nt" else "picture")
        cpp.write_text(fixture.replace("// PRODUCTION", production), encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                            "-Wno-unused-function", "-I" + args.headers, "-I" + str(ROOT / "gpu" / "vk"), str(cpp), "-o",
                            str(exe), "-pthread"], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: the shot asks did not compile with the stand-ins:\n" + (r.stderr or r.stdout)[-3000:])
        for case in CASES:
            name, crop = case[0], (case[5] if len(case) > 5 else "")
            r = subprocess.run([str(exe)] + [str(x) for x in case[:5]], capture_output=True, text=True, timeout=60,
                               env=dict(os.environ, PICTURE_DIR=tmp, CROP=crop))
            print((r.stdout + r.stderr).strip())
            if r.returncode:
                failed.append(name)
    if failed:
        raise SystemExit("FAIL: %d of %d cases: %s" % (len(failed), len(CASES), ", ".join(failed)))
    print("bug report picture: ok")


if __name__ == "__main__":
    main()
