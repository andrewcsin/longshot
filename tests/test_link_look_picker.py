"""The Link's colours page's maths and picker (gpu/vk/look_picker.h), compiled and run with no game, no ImGui and no GPU:

- HSV and RGB round trips over every channel step of 17 and the six hue sectors' edges, greys keeping their hue;
- the hex box (six digits, #abc refused, each refusal's reason) and the options file's link_tunic= value (RRGGBB, off, a bad
  value read as off);
- the lightness classes (too dark below L* 10, too bright above 95) on fixed vectors;
- the presets: the game's own first, unique names and colours, every hex valid, no warning on any;
- the picker's state machine, every input of the page: D-pad steps, A, B (back to the colours from before it opened), Esc (keep),
  X held (compare), Y (reset), the part keys, the sticks and triggers (a half push a fine step), the mouse, the wheel, the hex box;
- when the renderer is told: nothing when nothing changed, a burst of a hundred once, a drag about ten times a second with the
  last colour always arriving, a press at once, never twice in a frame.

Then the check checks itself: each of the breaks below, made in a copy of the header, must be caught by a failed CHECK (a break that
only stops the compiler does not count). The test is tests/test_link_look_picker.cpp.

    python -I -B tests/test_link_look_picker.py [--cxx g++]
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "gpu/vk/look_picker.h"

# (a line of the header, and what it reads instead: one rule broken each)
BREAKS = (
    ("if (n != 6) return kHexLength;", "if (n < 3) return kHexLength;"),                          # (#abc taken)
    ("return x <= 0.04045f ?", "return x <= 0.5f ?"),                                              # (the lightness curve)
    ("return l < kDarkBelow ? kTooDark", "return l < 5 ? kTooDark"),                                # (the dark limit)
    ("for (int i = 0; i < p.parts; i++) p.colour[i] = p.before[i], p.hsv[i] = hsv_of(p.colour[i], p.hsv[i]);",
     "for (int i = 0; i < p.parts; i++) p.hsv[i] = hsv_of(p.colour[i], p.hsv[i]);"),               # (B does not go back)
    ("if (d == 0) return o;", "if (d == 0) return {0, 0, o.v};"),                                  # (a grey forgets its hue)
    ("if (want == a.applied) return false;\n    if (a.any", "if (a.any"),                           # (told when nothing changed)
    ("now - a.at < kLiveGapNs", "now - a.at < 0"),                                                  # (no gap: told every frame)
    ("constexpr int64_t kLiveGapNs = 125000000;", "constexpr int64_t kLiveGapNs = 16000000;"),           # (a repaint every frame while dragging)
    ("r.smooth = by_stream && !by_press;", "r.smooth = false;"),                                       # (the stream's end is not told apart)
    ("return p.compare ? kGameColour : p.colour[part];", "return p.colour[part];"),               # (X shows nothing)
    ("if (dy) p.cursor = std::min(", "if (dx) p.cursor = std::min("),                               # (the hex box is stuck)
    ("p.held_for[axis] += dt;", "p.held_for[axis] += 0;"),                                          # (a held direction never speeds up)
    ("const float dt = std::clamp(in.dt, 0.0f, kMaxDt);", "const float dt = in.dt;"),              # (a slow frame jumps)
)


def build(cxx, root, out):
    subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", str(root / "tests/test_link_look_picker.cpp"), "-o", str(out)],
                   check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    header = HEADER.read_text(encoding="utf-8")
    for banned in ("imgui", "vulkan", "vk_internal", "windows.h"):
        if re.search(r'#include\s*[<"][^>"]*' + banned, header, re.I):
            raise SystemExit("look_picker.h includes " + banned + ": it is plain code, tested with no ImGui and no renderer")
    with tempfile.TemporaryDirectory(prefix="look-picker-") as tmp:
        work = Path(tmp)
        exe = work / "picker"
        build(args.cxx, ROOT, exe)
        subprocess.run([str(exe)], check=True)
        # (a copy of the tree's three files, one line broken at a time)
        copy = work / "tree"
        (copy / "tests").mkdir(parents=True)
        (copy / "gpu/vk").mkdir(parents=True)
        shutil.copy(ROOT / "tests/test_link_look_picker.cpp", copy / "tests")
        shutil.copy(ROOT / "gpu/vk/link_look.h", copy / "gpu/vk")
        for old, new in BREAKS:
            if header.count(old) != 1:
                raise SystemExit("the check's break %r is no line of look_picker.h (once): update BREAKS" % old)
            (copy / "gpu/vk/look_picker.h").write_text(header.replace(old, new), encoding="utf-8")
            broken = work / "broken"
            made = subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", str(copy / "tests/test_link_look_picker.cpp"),
                                   "-o", str(broken)], capture_output=True, text=True)
            if made.returncode:
                raise SystemExit("the break %r stops the compiler, not the check:\n%s" % (old, made.stderr[-600:]))
            ran = subprocess.run([str(broken)], capture_output=True, text=True)
            if ran.returncode == 0 or "FAIL line" not in ran.stdout:
                raise SystemExit("the break %r is not caught by the check" % old)
    print("PASS: the picker's checks pass, and each of %d breaks of look_picker.h fails one" % len(BREAKS))


if __name__ == "__main__":
    sys.exit(main())
