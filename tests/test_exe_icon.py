"""The game's exe has an icon (nx2/build.py exe_resources): the game's own (work/longshot_game.res, made from its .nup), else a
developer's picture (work/longshot.res), else Longshot's own (builder/setup/longshot.ico as work/longshot_brand.res). A
release's exe, built where there is no .nup, had none: no icon in its window (host/display.c loads icon 1) or its taskbar.
The .res is read back here: icon group 1 with every size of the .ico, each the .ico's own PNG. No game, no compiler.

    python -I -B tests/test_exe_icon.py
"""
import os
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import make_icon  # noqa: E402


def fail(message):
    print("FAIL: " + message)
    sys.exit(1)


def entries(res):
    """(type, name, data) of each entry of a .res"""
    out, at = [], 0
    while at < len(res):
        size, header = struct.unpack("<II", res[at:at + 8])
        kind, name = struct.unpack("<xxHxxH", res[at + 8:at + 16])
        out.append((kind, name, res[at + header:at + header + size]))
        at += header + size + (-size & 3)
    return out


def main():
    ico = (ROOT / "builder" / "setup" / "longshot.ico").read_bytes()
    images = make_icon.images_of_ico(ico)
    if [s for s, _ in images] != list(make_icon.SIZES):
        fail("builder/setup/longshot.ico's sizes are %s, not %s" % ([s for s, _ in images], list(make_icon.SIZES)))
    if make_icon.ico_of(images) != ico:
        fail("make_icon.ico_of does not write longshot.ico back as it is: images_of_ico read it wrong")
    # (the source: exe_resources links one, the game's first, then a developer's, then Longshot's own)
    build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    if "exe_resources() +" not in build or 'BRAND_ICON = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "builder", "setup", "longshot.ico")' not in build:
        fail("nx2/build.py does not link exe_resources() with Longshot's icon as the last one")
    sys.path.insert(0, str(ROOT / "nx2"))
    import importlib.util
    spec = importlib.util.spec_from_file_location("build", ROOT / "nx2" / "build.py")
    build_mod = importlib.util.module_from_spec(spec)
    try:
        spec.loader.exec_module(build_mod)
    except SystemExit:
        pass
    with tempfile.TemporaryDirectory(prefix="exe-icon-") as work:
        got = build_mod.exe_resources(work)
        if got != [os.path.join(work, build_mod.BRAND_RES)]:
            fail("with neither the game's nor a developer's .res, exe_resources gives %s, not Longshot's" % got)
        res = Path(got[0]).read_bytes()
        found = entries(res)
        icons = [(n, d) for k, n, d in found if k == 3]
        groups = [(n, d) for k, n, d in found if k == 14]
        if len(groups) != 1 or groups[0][0] != 1:
            fail("the .res has icon groups %s, not group 1 (what host/display.c loads)" % [n for n, _ in groups])
        if [d for _, d in icons] != [png for _, png in images]:
            fail("the .res's icons are not longshot.ico's images")
        count = struct.unpack("<HHH", groups[0][1][:6])[2]
        if count != len(images):
            fail("the icon group names %d images, the .ico has %d" % (count, len(images)))
        if build_mod.exe_resources(work) != got or Path(got[0]).read_bytes() != res:
            fail("a second build makes the .res again differently")
        for name in ("longshot.res", "longshot_game.res"):   # (a developer's picture, then the game's own: each wins over Longshot's)
            Path(work, name).write_bytes(make_icon.res_of(images[:1]))
            if build_mod.exe_resources(work) != [os.path.join(work, name)]:
                fail("%s is there, but exe_resources links %s" % (name, build_mod.exe_resources(work)))
    print("PASS: the exe's icon: the game's, a developer's, else Longshot's own (%d sizes)" % len(images))


if __name__ == "__main__":
    main()
