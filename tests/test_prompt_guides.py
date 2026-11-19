"""Game-free: the System page's controller guide laid out from the controls (host/prompt_guides.c), on every face's
picture, under the game's own controls and under wild ones.

Each case must give: every bound label row one line, the rows bound to one group of controls (the face buttons, the d-pad,
L1/L2, R1/R2) or to one control one bar and one line, lines of horizontal and vertical pieces only that neither cross nor
run into each other nor through a control they do not go to, every line ending on its control or its group's frame, the
rows inside the page and apart, and the game's own rows for its own controls. --renders DIR writes one picture per face and
case (the face's picture where the repository has it, else its parts as circles; the rows' action names in English): data
only, nothing of the game's.

python -I -B tests/test_prompt_guides.py [--cc cc] [--renders DIR]
"""
import argparse
import ctypes
import random
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "cc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import prompt_faces  # noqa: E402

PADS = ["south", "east", "west", "north", "back", "guide", "start", "lstick", "rstick", "lshoulder", "rshoulder", "up", "down",
        "left", "right", "ltrigger", "rtrigger", "rpaddle1", "lpaddle1", "rpaddle2", "lpaddle2"]
SW = ["a", "b", "x", "y", "ls", "rs", "l", "r", "zl", "zr", "plus", "minus", "left", "up", "right", "down"]
DEFAULT = ["east", "south", "north", "west", "lstick", "rstick", "lshoulder", "rshoulder", "ltrigger", "rtrigger", "start", "back",
           "left", "up", "right", "down"]
AREA = (0, 316, 1555, 1430)   # (host/prompt_guides.h PG_AREA_*)
SHOWN = list(SW)   # (every row shows once its action is unlocked: the d-pad's up and down too)
GROUPS = {"face": {"south", "east", "west", "north"}, "dpad": {"up", "down", "left", "right"},
          "l": {"lshoulder", "ltrigger"}, "r": {"rshoulder", "rtrigger"}}
NAMES = {"a": "Actions", "b": "Put Away", "x": "Jump", "y": "Attack", "ls": "Move", "rs": "Rotate Camera", "l": "Quick Select",
         "r": "Quick Select", "zl": "Target", "zr": "Use Item", "plus": "Open Menu", "minus": "Open Map", "left": "Play Ocarina",
         "right": "Talk to Navi", "up": "Toggle Accessory", "down": "Toggle Boots"}
SCALE, AT = 1.1136, (131.3, 462.6)   # (nx2/prompt_assets.py GUIDE_SCALE, GUIDE_AT: the picture's pixels to the guide's)
W, H = 1555, 1511
PG_SIDE = [1, 1, 1, 1, 0, 1, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0]   # (host/prompt_guides.c pg_row_side, pg_row_y: the game's page)
PG_Y = [140, -60, -160, -260, 140, -360, 340, 340, 440, 440, 240, 240, -85, 0, -170, -255]


class Part(ctypes.Structure):
    _fields_ = [("x", ctypes.c_float), ("y", ctypes.c_float), ("r", ctypes.c_float), ("on", ctypes.c_uint8),
                ("frm", ctypes.c_uint8)]


class Face(ctypes.Structure):
    _fields_ = [("part", Part * 21), ("nkeep", ctypes.c_int), ("keep", (ctypes.c_float * 4) * 8)]


class Box(ctypes.Structure):
    _fields_ = [("x0", ctypes.c_float), ("y0", ctypes.c_float), ("x1", ctypes.c_float), ("y1", ctypes.c_float)]


class Frame(ctypes.Structure):
    _fields_ = [("cx", ctypes.c_float), ("cy", ctypes.c_float), ("a", ctypes.c_float), ("b", ctypes.c_float),
                ("diamond", ctypes.c_uint8)]


class Layout(ctypes.Structure):
    _fields_ = [("row_y", ctypes.c_float * 16), ("row_side", ctypes.c_int8 * 16), ("strip_y", ctypes.c_float * 12), ("strip_h", ctypes.c_float * 12),
                ("nbox", ctypes.c_int), ("box", Box * 128), ("ndot", ctypes.c_int), ("dot", (ctypes.c_float * 2) * 16),
                ("nframe", ctypes.c_int), ("frame", Frame * 4), ("box_rows", ctypes.c_int * 128), ("dot_rows", ctypes.c_int * 16),
                ("frame_rows", ctypes.c_int * 4), ("hop_rows", ctypes.c_int * 32), ("nline", ctypes.c_int),
                ("line", ((ctypes.c_float * 2) * 25) * 16), ("line_n", ctypes.c_int * 16),
                ("line_cluster_rows", ctypes.c_int * 16), ("conflicts", ctypes.c_int), ("nhop", ctypes.c_int),
                ("hop", (ctypes.c_float * 2) * 32), ("as_game", ctypes.c_int)]


def build(cc, tmp):
    lib = Path(tmp) / "prompt_guides.so"
    subprocess.run([cc, "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "host" / "prompt_guides.c"), "-o",
                    str(lib), "-lm"], check=True)
    so = ctypes.CDLL(str(lib))
    so.pg_solve.argtypes = [ctypes.POINTER(Face), ctypes.POINTER(ctypes.c_int), ctypes.c_void_p, ctypes.POINTER(Layout)]
    so.pg_draw.argtypes = [ctypes.POINTER(Layout), ctypes.c_char_p]
    so.pg_guide_y.restype = ctypes.c_float
    so.pg_guide_y.argtypes = [ctypes.c_float]
    return so


def face_of(name):
    """the face's parts in guide pixels (nx2/prompt_assets.py guide_at): round ones, the shoulders' and paddles' points"""
    f = Face()
    keep = 0
    for p, v in prompt_faces.parts(name).items():
        if len(v) == 4:
            if keep < 8:
                f.keep[keep][:] = [v[0] * SCALE + AT[0], v[1] * SCALE + AT[1], v[2] * SCALE + AT[0], v[3] * SCALE + AT[1]]
                keep += 1
            continue
        if p not in PADS:
            continue
        q = f.part[PADS.index(p)]
        q.x, q.y, q.r, q.on = v[0] * SCALE + AT[0], v[1] * SCALE + AT[1], v[2] * SCALE, 1
        q.frm = 2 if "paddle" in p else 1 if v[2] == 0 else 0
    f.nkeep = keep
    return f


def rebind(binds, **changes):
    """binds with each change made as the Controls page makes it (host/nn_hid.c hos_bind): an input already bound to
    another button trades places with the one it replaces, so no input is on two buttons"""
    out = dict(binds)
    for s, p in changes.items():
        old = out[s]
        for o, q in out.items():
            if o != s and q == p:
                out[o] = old
        out[s] = p
    return out


def scenarios():
    """(name, {Switch button: pad input or None}): the game's controls, then wild ones; every one a page the Controls
    page can make (one input a button at most)"""
    d = dict(zip(SW, DEFAULT))
    out = [("default", d)]
    out.append(("abxy-swapped", rebind(d, a="south", b="east", x="west", y="north")))
    out.append(("face-and-dpad-swapped", rebind(d, a="right", b="down", x="up", y="left")))
    out.append(("shoulders-on-face", rebind(d, zl="north", l="east", zr="west", r="south")))
    out.append(("split-face", rebind(d, zl="north", l="east", minus="south", zr="west")))
    out.append(("shoulders-crossed", rebind(d, zl="rtrigger", l="rshoulder", zr="ltrigger", r="lshoulder")))
    out.append(("upside-down", rebind(d, zl="down", l="left", minus="rstick", ls="south", zr="up", r="north", plus="lstick",
                                      a="back", b="start", rs="ltrigger", left="rtrigger", right="lshoulder")))
    out.append(("small-buttons", rebind(d, a="guide", b="back", x="start", y="lstick")))
    out.append(("paddles", rebind(d, a="rpaddle1", b="lpaddle1", zl="rpaddle2", minus="lpaddle2")))
    out.append(("sticks-on-face", rebind(d, ls="north", rs="south", a="lstick", y="rstick")))
    out.append(("mirrored", rebind(d, a="west", y="east", zl="rtrigger", zr="ltrigger", l="rshoulder", r="lshoulder",
                                   minus="start", plus="back", ls="rstick", left="right")))
    crazy = random.Random(2026)
    for i in range(8):   # (the paddles and the guide button always in: controls the picture may not have)
        pads = ["rpaddle1", "lpaddle1", "rpaddle2", "lpaddle2", "guide"] + crazy.sample(
            [p for p in PADS if "paddle" not in p and p != "guide"], len(SW) - 5)
        crazy.shuffle(pads)
        out.append((f"crazy-{i}", dict(zip(SW, pads))))
    rnd = random.Random(1211)
    for i in range(10):
        pads = rnd.sample(PADS, len(SW))   # (any of the 21 inputs, paddles too; each on one button)
        out.append((f"random-{i}", dict(zip(SW, pads))))
    return out


def check(so, face, name, case, binds, lay):
    """the rules above; returns a list of failures"""
    bad = []
    if lay.conflicts:
        bad.append(f"{lay.conflicts} conflicts (crossing, touching or through a control)")
    for i in range(lay.nline):
        pts = [tuple(lay.line[i][k]) for k in range(lay.line_n[i])]
        for a, b in zip(pts, pts[1:]):
            if a[0] != b[0] and a[1] != b[1]:
                bad.append(f"line {i}: a slanted piece {a} -> {b}")
        segs = list(zip(pts, pts[1:]))   # (a line never meets itself again: no loop, no piece back over another)
        for j in range(len(segs)):
            for k in range(j + 2, len(segs)):
                (a0, a1), (b0, b1) = segs[j], segs[k]
                if (min(a0[0], a1[0]) - 6 <= max(b0[0], b1[0]) and min(b0[0], b1[0]) - 6 <= max(a0[0], a1[0]) and
                        min(a0[1], a1[1]) - 6 <= max(b0[1], b1[1]) and min(b0[1], b1[1]) - 6 <= max(a0[1], a1[1])):
                    bad.append(f"line {i}: pieces {j} and {k} meet (a loop)")
        for (a, b), (_, e) in zip(segs, segs[1:]):
            if (b[0] - a[0]) * (e[0] - b[0]) < 0 or (b[1] - a[1]) * (e[1] - b[1]) < 0:
                bad.append(f"line {i}: turns back on itself at {b}")
    shown = [s for s in SHOWN]
    ys = {s: lay.row_y[SW.index(s)] for s in shown}
    for side in (0, 1):
        col = sorted([ys[s] for s in shown if lay.row_side[SW.index(s)] == side] +
                     [ys[s] - 100 for s in ("a", "rs") if lay.row_side[SW.index(s)] == side == 1], reverse=True)   # (+ their second
                     # lines: on the right only, a label moved left goes without it)
        for a, b in zip(col, col[1:]):
            if a - b < 84.5:   # (the game's stacks: 85 apart)
                bad.append(f"rows on side {side} overlap: {a} and {b}")
        if col and (col[0] > 440.5 or col[-1] < -460.5):
            bad.append(f"rows on side {side} leave the page: {col[0]}..{col[-1]}")
    bound = [s for s in shown if binds[s] is not None]
    lines_rows = 0
    for i in range(lay.nline):
        lines_rows |= lay.line_cluster_rows[i]
    if case == "default" and lay.nhop:
        bad.append(f"{lay.nhop} jumps on the game's own controls")
    if case == "default" and name == "switch" and not lay.as_game:
        bad.append("the game's own controls do not give the game's own rows")
    if case == "default":
        for s in shown:
            if lay.row_side[SW.index(s)] != (s in ("a", "b", "x", "y", "rs", "r", "zr", "plus")):
                bad.append(f"default: row {s} moved to the other side")
    if case == "default" and name == "switch":
        for s in shown:
            if abs(ys[s] - so_row_y[SW.index(s)]) > 0.01:
                bad.append(f"default: row {s} at {ys[s]}, the game's {so_row_y[SW.index(s)]}")
    return bad


so_row_y = None


def render(so, path, face, name, binds, lay, img):
    from PIL import Image, ImageDraw
    page = Image.new("RGB", (W, H), (126, 92, 44))
    hand = prompt_faces.override(name, "Controller_Pro.png")
    if hand:
        pic = Image.open(hand).convert("RGBA")
        pic = pic.resize((round(pic.width * SCALE), round(pic.height * SCALE)))
        page.paste(pic, (round(AT[0]), round(AT[1])), pic)
    else:   # (a picture made from the game's: its parts only)
        d = ImageDraw.Draw(page)
        for i in range(21):
            q = face.part[i]
            if q.on:
                r = max(q.r, 6)
                d.ellipse((q.x - r, q.y - r, q.x + r, q.y + r), outline=(40, 30, 20), width=4)
    d = ImageDraw.Draw(page)
    a = AREA   # (where lines may go: dashed; the title's box above it)
    for x in range(int(a[0]), int(a[2]), 24):
        d.line((x, a[1], x + 12, a[1]), fill=(200, 170, 120), width=2)
        d.line((x, a[3], x + 12, a[3]), fill=(200, 170, 120), width=2)
    d.rectangle((111, 193, 1444, 309), outline=(90, 60, 30), width=2)
    d.text((W / 2 - 30, 240), "title", fill=(90, 60, 30))
    for i in range(11):   # (the strips' places: the label boxes the game draws)
        if lay.strip_h[i] <= 0:
            continue
        side = 0 if i < 5 else 1
        y = so.pg_guide_y(lay.strip_y[i])
        h = lay.strip_h[i] * 1.1107 / 2
        x0, x1 = (0, 146) if side == 0 else (1410, W)
        d.rectangle((x0, y - h, x1, y + h), fill=(70, 50, 25))
    for s in SHOWN:
        r = SW.index(s)
        y = so.pg_guide_y(lay.row_y[r])
        side = lay.row_side[SW.index(s)]
        pad = binds[s] or "-"
        text = f"{NAMES[s]} [{pad}]" if side == 0 else f"[{pad}] {NAMES[s]}"
        x = 130 - d.textlength(text) if side == 0 else 1425
        d.text((x, y - 6), text, fill=(250, 240, 220))
        if s in ("a", "rs") and side == 1:   # (its second line: a pane of the right side's, none on the left)
            sub = "Dash (Hold)" if s == "a" else "Reset Camera (Press)"
            sx = 1425
            d.text((sx, so.pg_guide_y(lay.row_y[r] - 100) - 6), sub, fill=(200, 190, 170))
    white = Image.frombytes("L", (W, H), img)
    page.paste((255, 255, 255), (0, 0), white)
    d.text((20, 20), f"{name} / {path.stem.split('.', 1)[1]}  conflicts {lay.conflicts}", fill=(255, 255, 255))
    page.resize((W // 2, H // 2)).save(path)


# ---- the keyboard face: the game's page and lines (the Switch's), each label's icon the first key bound to its button.
# The label's parts as the page has them (PaControllerKeyL_00 / R_00, layout units): the icon box 108 wide, centred
# 213.3 out from the part; the action's text up to 168 (170 on the right) from it, on the bar's side of the icon. The
# icons' and the text's sizes here are estimates (the game's fonts are not read): the game is the reference
KEY_ICON_X, KEY_TEXT_X = 213.3, (168.0, 170.0)


def key_scenarios():
    """(name, {Switch button: key code}): longshot's keys, then wild ones from every key and mouse button the face draws"""
    import prompt_keys
    out = [("default", dict(zip(SW, prompt_keys.DEFAULT)))]
    words = sorted(prompt_keys.LABELS)   # (the keys drawn wide, with their name)
    out.append(("all-words", dict(zip(SW, (words * 2)[:len(SW)]))))
    codes = sorted(set(prompt_keys.KEYS) | set(prompt_keys.LABELS))
    rnd = random.Random(1211)
    for i in range(6):
        out.append((f"crazy-{i}", dict(zip(SW, rnd.sample(codes, len(SW))))))
    return out


def render_keys(path, case, keys):
    """the label columns at the game's places, each key's icon by its text, each side's text moved off its icons as
    host/prompts.c layout_runs does (by the widest one's extra past a key's width, and LABEL_GAP); a red box where an icon
    still meets its text; returns those rows. Move and Rotate Camera show their stick's icon: W A S D, the mouse"""
    import prompt_keys
    from PIL import Image, ImageDraw, ImageFont
    otf = str(ROOT / "third_party" / "kenney_input_keyboard" / prompt_keys.FONT)
    kfont = ImageFont.truetype(otf, 62)
    from fontTools.ttLib import TTFont
    cmap = {v: k for k, v in TTFont(otf).getBestCmap().items()}
    tfont = ImageFont.load_default(34)
    wfont = ImageFont.load_default(22)
    cw, ch = 2300, 1300
    page = Image.new("RGB", (cw, ch), (126, 92, 44))
    d = ImageDraw.Draw(page)
    X = lambda lx: cw / 2 + lx   # noqa: E731 (layout units, 1 a pixel; y up)
    Y = lambda ly: ch / 2 - ly + 60   # noqa: E731
    fits = 72   # (nx2/prompt_assets.py HINT_FITS x HINT_SCALE: a key's icon as wide as the game's spacing holds)
    word_k = (fits + 60 - 22) / d.textlength("Num0", font=wfont)   # (a four-letter word key: 60 more, measured in the game's font)
    icons = {}
    for s in SHOWN:   # (each row's icon: a word key's box, or Kenney's glyph; and its width)
        word = "WASD" if s == "ls" else prompt_keys.LABELS.get(keys[s]) if s != "rs" else None
        if word:
            icons[s] = ("word", word, max(fits, d.textlength(word, font=wfont) * word_k + 22))
        else:
            name = "mouse_move" if s == "rs" else prompt_keys.kenney_name(keys[s])
            g = chr(cmap[name]) if name in cmap else chr(cmap["keyboard_any"])
            box = d.textbbox((0, 0), g, font=kfont, anchor="mm")
            icons[s] = ("glyph", g, box[2] - box[0])
    shift = [0.0, 0.0]
    for s in SHOWN:
        e = icons[s][2] - fits
        if e > 0:
            side = PG_SIDE[SW.index(s)]
            shift[side] = max(shift[side], e + 6)   # (host/prompts.c LABEL_GAP)
    met = []
    for s in SHOWN:
        r = SW.index(s)
        side, ly = PG_SIDE[r], PG_Y[r]
        part = -848.0 if side == 0 else 848.0
        sign = 1 if side == 0 else -1
        ix = part + sign * KEY_ICON_X
        d.rectangle((X(-573 if side == 0 else 564), Y(ly) - 42, X(-564 if side == 0 else 573), Y(ly) + 42), fill=(255, 255, 255))
        kind, what, w = icons[s]
        if kind == "word":
            box = (X(ix) - w / 2, Y(ly + 8) - 28, X(ix) + w / 2, Y(ly + 8) + 28)
            d.rounded_rectangle(box, 10, outline=(255, 255, 255), width=4)
            d.text(((box[0] + box[2]) / 2, Y(ly + 8)), what, font=wfont, fill=(255, 255, 255), anchor="mm")
        else:
            box = d.textbbox((X(ix), Y(ly + 8)), what, font=kfont, anchor="mm")
            d.text((X(ix), Y(ly + 8)), what, font=kfont, fill=(255, 255, 255), anchor="mm")
        tx = part + sign * (KEY_TEXT_X[side] - shift[side])
        tb = d.textbbox((X(tx), Y(ly + 4)), NAMES[s], font=tfont, anchor="rm" if side == 0 else "lm")
        d.text((X(tx), Y(ly + 4)), NAMES[s], font=tfont, fill=(250, 240, 220), anchor="rm" if side == 0 else "lm")
        gap = box[0] - tb[2] if side == 0 else tb[0] - box[2]
        if gap < 4:
            met.append(s)
            d.rectangle((min(box[0], tb[0]) - 4, box[1] - 4, max(box[2], tb[2]) + 4, box[3] + 4), outline=(230, 40, 30), width=3)
    d.text((20, 20), f"keyboard / {case}: texts moved {shift[0]:.0f} (left), {shift[1]:.0f} (right)", fill=(255, 255, 255),
           font=wfont)
    page.resize((cw // 2, ch // 2)).save(path)
    return met


def formats():
    """the build's guides.bin and guide.bin as host/prompts.c reads them: a texture's record, the pad parts"""
    import re
    import prompt_assets
    import struct
    bad = []
    host = (ROOT / "host" / "prompts.c").read_text()
    size = struct.calcsize("<IHHB3x")
    if f"NEED({size} * GUIDE_TEX)" not in host or f"at += {size})" not in host:
        bad.append(f"guides.bin: a texture's record is {size} bytes (nx2/prompt_assets.py), not what guide_parse steps")
    pads = int(re.search(r"#define PG_PADS (\d+)", (ROOT / "host" / "prompt_guides.h").read_text()).group(1))
    if len(prompt_assets.GUIDE_PADS) != pads:
        bad.append(f"guide.bin: {len(prompt_assets.GUIDE_PADS)} pad parts written, PG_PADS {pads} read")
    for b in bad:
        print(f"FAIL {b}")
    return len(bad)


def main():
    global so_row_y
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--renders")
    a = ap.parse_args()
    faces = ["switch"] + [f for f in prompt_faces.FACES if prompt_faces.parts(f)]
    fails = formats()
    with tempfile.TemporaryDirectory() as tmp:
        so = build(a.cc, tmp)
        so_row_y = (ctypes.c_float * 16).in_dll(so, "pg_row_y")
        out = Path(a.renders) if a.renders else None
        if out:
            out.mkdir(parents=True, exist_ok=True)
        img = ctypes.create_string_buffer(W * H)
        for name in faces:
            face = face_of(name)
            for case, binds in scenarios():
                bind = (ctypes.c_int * 16)(*[PADS.index(binds[s]) if binds.get(s) else -1 for s in SW])
                binds = {**binds, "ls": "lstick", "rs": "rstick"}   # (as the page has them: Move and Rotate Camera, the sticks)
                lay = Layout()
                if not so.pg_solve(ctypes.byref(face), bind, None, ctypes.byref(lay)):
                    print(f"FAIL {name}/{case}: no layout")
                    fails += 1
                    continue
                bad = check(so, face, name, case, {s: binds.get(s) for s in SW}, lay)
                for b in bad:
                    print(f"FAIL {name}/{case}: {b}")
                wrong = [s for s in SHOWN if binds.get(s) and face.part[PADS.index(binds[s])].on and
                         (face.part[PADS.index(binds[s])].x > W / 2) != bool(lay.row_side[SW.index(s)])]
                if wrong:
                    print(f"note {name}/{case}: {len(wrong)} labels away from their control's side ({' '.join(wrong)})")
                if lay.nhop:
                    print(f"note {name}/{case}: {lay.nhop} jumps (no clean page found: the last resort)")
                fails += bool(bad)
                if out:
                    so.pg_draw(ctypes.byref(lay), img)
                    render(so, out / f"{name}.{case}.png", face, name, binds, lay, img.raw)
        if out:   # (the keyboard face: the game's page, the Switch's lines; only its labels' icons change)
            for case, keys in key_scenarios():
                met = render_keys(out / f"keyboard.{case}.png", case, keys)
                if met:
                    print(f"note keyboard/{case}: {len(met)} key icons reach their label's text ({' '.join(met)})")
    if fails:
        print(f"FAIL: {fails} cases")
        return 1
    print("prompt guides: every face and case laid out clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
