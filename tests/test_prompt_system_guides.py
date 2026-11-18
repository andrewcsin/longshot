"""Game-free: the System page's guide lines and page variants, across every face and layout.

Issue 1211: a line from any label must reach any pad input it can be bound to, on all five guide textures, and the
keyboard face must have its own bindings panel. These checks drive the build's tables with synthetic textures and panes,
so they run without a RomFS or the prompt packages.

python -I -B tests/test_prompt_system_guides.py
"""
import struct
import sys
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import prompt_assets as P  # noqa: E402
import prompt_faces  # noqa: E402

SIZE = (1555, 1511)
PADS_INDEX = {pad: i for i, pad in enumerate(P.PADS)}


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    from PIL import Image, ImageChops, ImageDraw

    check(len(P.GUIDES) == 5, f"only {len(P.GUIDES)} guide textures are built (the game has five)")
    check("keyboard" in P.PAGE_LAYOUTS and "system" in P.PAGE_LAYOUTS["keyboard"],
          "no keyboard bindings panel for the System page")

    P.GUIDE_GRID = 16   # (coarser grid: same endpoints, seconds instead of minutes)
    tex = {n: (n,) for n in P.GUIDES}
    nslots = len(P.GUIDE_PAGES["system"])
    for face in prompt_faces.FACES:
        where = P.parts(face)
        ims = []
        for _ in P.GUIDES:
            im = Image.new("L", SIZE, 0)
            d = ImageDraw.Draw(im)
            for x in P.BARS:
                d.rectangle((x - 1, 250, x + 1, 1400), fill=255)
            ims.append(im)

        def decode(_b, t, ims=ims):
            return ims[P.GUIDES.index(t[0])]

        # every slot has one line for every pad input (the browser picks by the current binding)
        def dummy(*_a, **_kw):
            im = Image.new("L", SIZE, 0)
            im.putpixel((0, 0), 255)
            return im

        with mock.patch.object(P, "decode", side_effect=decode), mock.patch.object(P, "runs", return_value=[(0, b"x")]), \
             mock.patch.object(P, "guide_line", side_effect=dummy), mock.patch.object(P, "guide_frame", side_effect=dummy):
            entries = P.guide_page_lines(b"", tex, face)
        want = sum(len({s} | ({P.PAD_SW[p] for p in P.GUIDE_GROUPS[g] if p in P.PAD_SW} | {s}) if g else {s})
                   for _t, _b, _r, s, g in P.GUIDE_PAGES["system"]) * len(P.PADS)
        check(len(entries) == want, f"{face}: {len(entries)} guide entries, want {want} (group lines under every member)")
        chosen = {(sw, pad) for sw, pad, _ in entries}
        for _tx, _bar, _row, sw, _group in P.GUIDE_PAGES["system"]:
            for pad in P.PADS:
                check((P.SW[sw], PADS_INDEX[pad]) in chosen, f"{face}: no line for {sw} on {pad}")

        # each slot's default line reaches its part (or frames its group)
        stays = Image.new("L", SIZE, 0)
        for _tx, bar, row, sw, group in P.GUIDE_PAGES["system"]:
            pad = P.DEFAULT[P.SW[sw]]
            if group and pad in P.GUIDE_GROUPS[group]:
                im = P.guide_frame(SIZE, bar, row, where, P.GUIDE_GROUPS[group], stays)
            else:
                im = P.guide_line(SIZE, bar, row, where, pad, stays)
            check(im.getbbox() is not None, f"{face}: empty line for {sw} on {pad}")
            stays = ImageChops.lighter(stays, im)

    # the switch face keeps the game's images; no generated lines and no page variant
    with mock.patch.object(P, "decode", side_effect=lambda b, t: Image.new("L", SIZE, 0)):
        check(P.guide_page_lines(b"", tex, "switch") == [], "switch face: generated guide lines")
    check(P.page_entries(b"", "switch") == [], "switch face: a page variant")

    # the keyboard panel: a hide and a move per pane, in every copy of the layout
    with mock.patch.object(P, "layout_copies", return_value=[(0, 0x2000), (0x2000, 0x4000)]), \
         mock.patch.object(P, "layout_panes", return_value={"Pa_Controller_00": 0x100, "N_ZL_00": 0x200}):
        runs = P.page_entries(b"\0" * 0x4000, "keyboard")
    check(len(runs) == 2, f"keyboard page: {len(runs)} runs, want the hidden pane in both copies")
    check(all(struct.unpack("<f", r[1])[0] == 10000.0 for r in runs),
          "keyboard page: a pane was not moved off the page")

    print(f"ok: {len(P.GUIDES)} guide textures, {len(prompt_faces.FACES)} faces x {nslots} slots x "
          f"{len(P.PADS)} inputs, and a keyboard page variant")


if __name__ == "__main__":
    main()
