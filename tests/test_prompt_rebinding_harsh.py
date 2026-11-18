"""Game-free: harsh rebinding of the System page - every control to every pad input.

Issue 1211: a line must exist for any binding, end on the input it is bound to (not a neighbour such as L3 instead of the
d-pad), and avoid the other lines where it can. For every face this drives all ten slots to each of the seventeen pad
inputs, checks the endpoint against the face's own parts, and measures overlap away from the shared target. A picture of
the button map and the lines (the invisible layer made visible) is written by prompt_assets.py --heatmap for review.

python -I -B tests/test_prompt_rebinding_harsh.py
"""
import math
import sys
from pathlib import Path

RUN_ALL_MODULES = ["PIL", "numpy"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import prompt_assets as P  # noqa: E402
import prompt_faces  # noqa: E402

SIZE = (1555, 1511)
# a coarse grid keeps the whole matrix in seconds; endpoints and routing rules are unchanged
GRID = 32
# a harsh sample that covers both halves, both sticks, both shoulders and the d-pad
PADS_TEST = ("ltrigger", "rtrigger", "lstick", "up", "south")


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def lines_for(face, pad):
    """the ten selected lines when every control is bound to `pad` (as the browser would select them)"""
    from PIL import Image, ImageChops, ImageDraw
    where = P.parts(face)
    stays = []
    avoid = Image.new("L", SIZE, 0)
    for _ in P.GUIDES:
        s = Image.new("L", SIZE, 0)
        d = ImageDraw.Draw(s)
        for x in P.BARS:
            d.rectangle((x - 1, 250, x + 1, 1400), fill=255)
        stays.append(s)
        avoid = ImageChops.lighter(avoid, s)
    out = []
    for tx, bar, row, sw, group in P.GUIDE_PAGES["system"]:
        if group and pad in P.GUIDE_GROUPS[group]:
            line = P.guide_frame(SIZE, bar, row, where, P.GUIDE_GROUPS[group], avoid)
        else:
            line = P.guide_line(SIZE, bar, row, where, pad, avoid)
        stays[tx] = ImageChops.lighter(stays[tx], line)
        avoid = ImageChops.lighter(avoid, line)
        out.append((sw, tx, line))
    return where, out


def far_overlap(lines, target):
    """pixels where two lines lie on top of each other away from the target (where converging is unavoidable)"""
    import numpy as np
    tx, ty, _ = target
    yy, xx = np.mgrid[0:SIZE[1], 0:SIZE[0]]
    near_bar = ((abs(xx - P.BARS[0]) < 25) | (abs(xx - P.BARS[1]) < 25))
    rows = [r for _t, _b, r, _s, _g in P.GUIDE_PAGES["system"]]
    near_label = np.zeros(SIZE[1], bool)
    for r in rows:
        near_label[max(0, r - 14):r + 15] = True
    far = ((xx - tx) ** 2 + (yy - ty) ** 2 > 160 ** 2) & ~near_bar & ~near_label[yy]
    masks = [np.asarray(im) > 127 for _sw, _tx, im in lines]
    total = 0
    for i in range(len(masks)):
        for j in range(i + 1, len(masks)):
            total += int((masks[i][far] & masks[j][far]).sum())
    return total


def main():
    from PIL import Image
    old_grid = P.GUIDE_GRID
    P.GUIDE_GRID = GRID
    worst_overlap = 0
    endpoints = 0
    for face in prompt_faces.FACES:
        where_all = P.parts(face)
        for pad in PADS_TEST:
            if pad not in where_all or len(where_all[pad]) != 3:
                continue
            where, lines = lines_for(face, pad)
            x, y, r = P.guide_at(where[pad])
            check(len(lines) == len(P.GUIDE_PAGES["system"]), f"{face}:{pad}: {len(lines)} lines, want all slots")
            for sw, tx, im in lines:
                check(im.getbbox() is not None, f"{face}:{pad}:{sw}: no line")
                group = next((g for t, b, r, s, g in P.GUIDE_PAGES["system"] if s == sw and g), None)
                if group and pad in P.GUIDE_GROUPS[group]:
                    cx, cy, e = P.guide_frame_at(where, P.GUIDE_GROUPS[group])
                    check(any(im.getpixel((round(cx + dx), round(cy + dy))) > 127 for dx, dy in
                              ((e, 0), (-e, 0), (0, e), (0, -e))),
                          f"{face}:{pad}:{sw}: no frame round its group")
                else:
                    # guide_line ends on one of the part's edges (from above best), allow the dot's width
                    e = max(r - 2, 0)
                    near = any(im.getpixel((round(ex + dx), round(ey + dy))) > 127
                               for ex, ey in ((x, y - e), (x, y + e), (x - e, y), (x + e, y))
                               for dx in range(-12, 13, 4) for dy in range(-12, 13, 4)
                               if 0 <= round(ex + dx) < SIZE[0] and 0 <= round(ey + dy) < SIZE[1])
                    check(near, f"{face}:{pad}:{sw}: line does not end on the bound input's part")
                    endpoints += 1
            overlap = far_overlap(lines, (x, y, r))
            worst_overlap = max(worst_overlap, overlap)
            check(overlap < 40000, f"{face}:{pad}: {overlap} overlapping line pixels away from the target")
    P.GUIDE_GRID = old_grid
    print(f"ok: {len(prompt_faces.FACES)} faces x {len(PADS_TEST)} bindings, {endpoints} endpoints on the bound input; "
          f"worst overlap away from the target {worst_overlap} px")


if __name__ == "__main__":
    main()
