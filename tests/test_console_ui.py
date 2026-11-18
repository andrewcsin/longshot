"""The developer console's UI model and layout (gpu/vk/console_ui.h, console_layout.h), with no game, no GPU and no window.

tests/console_ui_test.cpp is built and run with a fake clock:
  the slide (200 ms to any height, eased out, reversible from where it is, nothing drawn while closed and at rest, the press
  that opens it gives the keyboard to the console at once and the press that closes it gives it back at once),
  the input line (255 bytes of printable ASCII, a caret, sideways scrolling; ` and ~ never go in), the history (dedupe, the bound
  of 100, the unsent line comes back, the file's text and the file itself: round trip, bad lines left out, a missing or
  unwritable file is an empty history and never an error), wrapping (a blank where it can, two cells narrower for the rows after
  the first, nothing lost), the output ring (append only, 200 lines of 320 bytes, a view pinned to its line while output
  arrives, scrolled by rows, a new width keeps the line), the notify lines (the last 4, each with its own clock, a fade over the
  last half second, cleared by the toggle), the keys (Enter, Esc, Tab that prints the candidates and puts in the common prefix,
  cycles with Tab and Shift+Tab, prints the usage when there is nothing to complete, PgUp and PgDn half a page, the wheel 3
  rows, Ctrl+Home and Ctrl+End), the answers' colours and words, the controller's picker, and the layout: rows and columns per
  height at 720p, 1080p, 1440p and 4K, ultrawide, the three Menu sizes, the parts from the bottom up in a sweep of windows
  from 640x360 to 5120x1440, and the notify strip's band clear of the FPS counter in each of its four corners.

tests/console_draw_test.cpp records the calls gpu/vk/console_draw.h makes on a fake sink: nothing while closed at rest; the plate's
fill first (80 % opaque, 90 % at Full) and the gold line and its hair last; the output's rows oldest first, a row apart, in their
colours, a Tab list's name bright and its text dim, a wrapped row two cells in; the "^" row only while scrolled back; the "]" line
with its caret block (changing every 250 ms, the character under it dark) and its sideways scroll; the room badge, the chips, the
picker; the version at the right margin; every call moving with the plate's bottom edge as it slides; and the notify lines in the
strip (a backing, the cut with "...", the fade).

python -I -B tests/test_console_ui.py [--cxx c++] [--root OTHER_CHECKOUT]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def build_and_run(cxx, root, name, extra=()):
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    with tempfile.TemporaryDirectory(prefix="console-ui-") as tmp:
        exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
        src = Path(root) / "tests" / (name + ".cpp")
        cmd = [cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", str(src), "-o", str(exe)]
        r = subprocess.run(cmd, capture_output=True, text=True, creationflags=flags)
        if r.returncode:
            sys.stderr.write(r.stdout + r.stderr)
            raise SystemExit("FAIL: %s did not compile" % name)
        r = subprocess.run([str(exe), tmp, *extra], capture_output=True, text=True, timeout=300, creationflags=flags)
        if r.returncode:
            sys.stderr.write(r.stdout + r.stderr)
            raise SystemExit("FAIL: %s: %d check(s) failed" % (name, r.stderr.count("FAIL ")))
        return r.stdout.strip()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="c++")
    p.add_argument("--root", default=str(ROOT), help="another checkout to take the headers and the programs from (mutation runs)")
    a = p.parse_args()
    print(build_and_run(a.cxx, a.root, "console_ui_test"))
    print(build_and_run(a.cxx, a.root, "console_draw_test"))
    print(build_and_run(a.cxx, a.root, "console_pump_test"))
    print("PASS: the console's model, layout and draw calls")


if __name__ == "__main__":
    main()
