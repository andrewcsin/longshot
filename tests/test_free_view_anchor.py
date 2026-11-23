"""The free camera's hook goes at the head of the view's loop in f_804e48c0: the hook site camera.view (host/game/sites.toml),
before the instruction at +0x7a8, with host/oot_sites.c's callback hos_oot_free_view(c, x20).

A before site is placed by the instruction's address, on every way into it: the loop's entry and each time round, whatever
the lift writes there.

python -I -B tests/test_free_view_anchor.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from sitecheck import check, site, callback, hooks  # noqa: E402


def main():
    x = site("camera.view", "f_804e48c0", "before", 0x7a8)
    check("x20:ptr:view" in x.args, "the site does not name the view")
    check("return;" not in hooks.line(x), "the hook leaves the loop")
    check("hos_oot_free_view(c, c->x[20]);\n    return 0;" in callback("int hos_site_camera_view("),
          "the callback does not hand the view to hos_oot_free_view")
    print("PASS: the free camera's hook is a before site at the head of the view's loop")


if __name__ == "__main__":
    main()
