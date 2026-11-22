"""The lifted code's play profile (assets/profiles/longshot_game.profdata.xz, nx2/make_game.py game_profile_for): unpacked into
the work folder and given to nx2/build.py as RX_PGO by default; left out when the developer set RX_PGO (gen, or another
profile), when the checkout has its own work/longshot_pieces.prof, with LONGSHOT_GAME_PROFILE=0, with RX_FP_NATIVE=0 (it was
recorded from the native float headers), and when the compiler cannot read it. No compiler, no game.

python -I -B tests/test_game_pgo.py
"""
import importlib.util
import lzma
import os
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("make_game_under_test", ROOT / "nx2" / "make_game.py")
make_game = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_game)


def check(what, ok):
    if not ok:
        raise SystemExit("FAIL: " + what)


def main():
    data = b"\xffprofile bytes\x00" * 64
    with tempfile.TemporaryDirectory(prefix="longshot-game-pgo-") as tmp:
        root, work = os.path.join(tmp, "checkout"), os.path.join(tmp, "work")
        os.makedirs(os.path.join(root, "work"))
        os.makedirs(os.path.join(root, "assets", "profiles"))
        os.makedirs(work)

        def get(environ, readable=lambda p: True):
            return make_game.game_profile_for(work, environ, readable=readable, root=root)

        check("no committed profile: none", get({}) is None)
        with open(os.path.join(root, make_game.GAME_PROFILE_SHIPPED), "wb") as f:
            f.write(lzma.compress(data))
        prof = get({})
        check("the committed profile is given", prof == os.path.join(work, make_game.GAME_PROFILE_UNPACKED))
        check("unpacked as committed", open(prof, "rb").read() == data)
        before = os.path.getmtime(prof)
        check("given again", get({}) == prof)
        check("not written again when the same", os.path.getmtime(prof) == before)
        check("RX_PGO=gen stands", get({"RX_PGO": "gen"}) is None)
        check("another RX_PGO stands", get({"RX_PGO": "x.prof"}) is None)
        for v in ("0", "off", "no", "false"):
            check("LONGSHOT_GAME_PROFILE=%s: none" % v, get({"LONGSHOT_GAME_PROFILE": v}) is None)
            check("RX_FP_NATIVE=%s: none" % v, get({"RX_FP_NATIVE": v}) is None)
        check("RX_FP_NATIVE=1: given", get({"RX_FP_NATIVE": "1"}) == prof)
        check("a compiler that cannot read it: none", get({}, readable=lambda p: False) is None)
        open(os.path.join(root, "work", "longshot_pieces.prof"), "wb").close()
        check("the checkout's own work/longshot_pieces.prof: none from here (main uses that)", get({}) is None)
    print("game pgo: pass")


if __name__ == "__main__":
    main()
