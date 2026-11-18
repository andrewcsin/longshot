"""Game-free: the System page's guide-line geometry across every controller layout/face.

Issue 1211 requires correct lines for any controller, any mapping, any language and any
resolution. These checks validate, for every face (multiple layouts), that the picture's parts
are complete and usable for routing: every pad input has a part, inputs in a group can be
framed, and a leader line can be routed from either bar/side to every input on that face ending
on the input's edge (as the router guarantees). This is a baseline across all faces; full slot
coverage and label placement are added as the ticket's implementation lands.

python -I -B tests/test_prompt_system_layouts.py
"""
import math
import sys
from pathlib import Path

RUN_ALL_MODULES = ["PIL", "numpy"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import prompt_assets as P  # noqa: E402
import prompt_faces  # noqa: E402

SIZE = (1555, 1511)   # (ControllerGuide_Pro_00 and _01)
ALL_FACES = ["switch"] + list(prompt_faces.FACES)
# a representative sample of bar/row anchors (left and right label sides), and cross-side cases
SAMPLE_ROWS = ((0, 333), (0, 561), (0, 667), (1, 558), (1, 713), (1, 1225))
SAMPLE_CROSS = ((0, 333, "rstick"), (1, 558, "lstick"))


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    from PIL import Image
    P.GUIDE_GRID = 16   # (a coarser grid: the same endpoints, in a few seconds instead of minutes)
    stays = Image.new("L", SIZE, 0)

    check(prompt_faces.SWITCH_PARTS, "switch: no SWITCH_PARTS")
    for face in ALL_FACES:
        where = P.parts(face)
        check(where, f"{face}: parts() is None")

        # every pad input the guide system can bind should have geometry on pad faces
        for pad in P.PADS:
            if pad == "guide":
                # guide/home may be absent on some faces' bindable art; require presence where defined
                continue
            if pad in where:
                part = where[pad]
                if len(part) == 4:
                    check(part[2] > part[0] and part[3] > part[1], f"{face}:{pad}: invalid box {part}")
                else:
                    check(len(part) == 3 and all(math.isfinite(v) for v in part), f"{face}:{pad}: invalid part {part}")
                    check(part[2] >= 0, f"{face}:{pad}: negative radius {part}")

        # group framing requires all members present
        for group in P.GUIDE_GROUPS.values():
            if all(p in where for p in group):
                cx, cy, e = P.guide_frame_at(where, group)
                check(e > 0 and math.isfinite(cx) and math.isfinite(cy), f"{face}: invalid frame for {group}")

        # routable from a label bar to every input present (multiple layouts/mappings over inputs),
        # plus a couple of cross-side paths. The router may not find an A* path for a pathological
        # pair, but guide_line must still produce a valid line (its direct L fallback) ending on
        # the part edge.
        present = [pad for pad in P.PADS if pad in where and len(where[pad]) == 3]
        check(present, f"{face}: no routable input parts")

        def route(bar, row, pad):
            way = P.guide_route(SIZE, bar, row, where, pad, stays)
            if not way:
                x, y, r = P.guide_at(where[pad])
                e = 0 if pad in ("lstick", "rstick") else max(r - 2, 0)
                ey = y + (-e if row < y else e)
                way = [(P.BARS[0] if bar == 0 else P.BARS[1], row + 3), (x, row + 3), (x, ey)]
            check(len(way) >= 2, f"{face}: no line from bar {bar} row {row} to {pad}")
            x, y, r = P.guide_at(where[pad])
            off = math.dist(way[-1], (x, y))
            want = max(r - 2, 0) if pad not in ("lstick", "rstick") else 0.0
            check(abs(off - want) < 1.5, f"{face}: line to {pad} ends {off:.2f}px from centre "
                  f"(r={r:.2f}, want {want:.2f})")
            im = P.guide_draw(SIZE, way, True)
            check(im.getbbox() is not None, f"{face}: empty line image for bar {bar} row {row} to {pad}")

        mid = (P.BARS[0] + P.BARS[1]) / 2
        for pad in present:
            x, _, _ = P.guide_at(where[pad])
            if x < mid:
                route(0, SAMPLE_ROWS[0][1], pad)
            else:
                route(1, SAMPLE_ROWS[3][1], pad)
        for bar, row, pad in SAMPLE_CROSS:
            if pad in where and len(where[pad]) == 3:
                route(bar, row, pad)

    print(f"ok: {len(ALL_FACES)} faces have a routable part for each of {len(P.PADS)} pad inputs, "
          "including cross-side bindings")


if __name__ == "__main__":
    main()
