"""The crash window's buttons keep labels short enough to be drawn whole (host/hos_crash_dialog.c show()).

SDL's message box gives every button the width the longest label needs, and on a scaled Windows screen it measures the
text narrower than it draws it: "Open the log folder" was cut to "pen the log fold" (issue 1058). Labels of 12 characters or
fewer were drawn whole at the same scale ("Log folder"). Game-free: the labels read from the source.

    python -I -B tests/test_crash_buttons.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import srccut   # noqa: E402

LONGEST = 12


def main():
    src = (ROOT / "host" / "hos_crash_dialog.c").read_text(encoding="utf-8")
    show = srccut.block(src, "static void show(Shown *s) {", where="host/hos_crash_dialog.c")
    m = re.search(r"const char \*const buttons\[\] = \{([^}]*)\};", show)
    if not m:
        print("FAIL: no buttons[] in show()")
        return 1
    labels = re.findall(r'"([^"]*)"', m.group(1))
    long = [l for l in labels if len(l) > LONGEST]
    if len(labels) != 3 or long:
        print("FAIL: the crash window's buttons %r: %s" % (labels, "over %d characters: %r" % (LONGEST, long) if long else "not three"))
        return 1
    print("OK: the crash window's buttons %r, each %d characters or fewer" % (labels, LONGEST))
    return 0


if __name__ == "__main__":
    sys.exit(main())
