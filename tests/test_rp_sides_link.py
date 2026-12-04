#!/usr/bin/env python3
"""The renderer split's two sides each link alone.

test_rp_marshal.py builds the game's and the renderer's halves into one program, so a function one side calls but only
the other side's section of gpu/proc/rp_custom.c defines links there and fails only in the real build (rpg_nvn_submit and
rpg_nvn_submit_q once sat in the RP_GEN_RENDER section: the game's executable did not link). Here each side's unit is
compiled alone, as the build compiles it:

- the game's: host/rp_game.c (RP_GEN_GAME, the transport, the marshalling and rp_custom.c included whole);
- the renderer's: gpu/proc/rp_stub.c (RP_GEN_RENDER, the same).

Each object is then linked into a shared library with --no-undefined against generated stand-ins: one for every symbol
it needs from outside the split's own code (libc, the host, the renderer library's mkwvk_*). No stand-in is made for the
split's own names (rp_, rpx_, rpg_, rpr_, rpw_, rpd_, rps_, rpk_, rpb_), so one of them missing fails the link and is
named here. The renderer's window module (rp_window_*) is the one exception: rp_window.c (Linux) or rp_window_win.c
(Windows) defines it, built beside rp_stub.c, and this checks that it does. Linux only; needs clang or cc.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OWN = re.compile(r"^(rp|rpx|rpg|rpr|rpw|rpd|rps|rpk|rpb)_")
WINDOW = re.compile(r"^rp_window_")
FLAGS = ["-std=gnu11", "-O1", "-fPIC", "-D_GNU_SOURCE", "-w", "-I", str(ROOT)]
SIDES = [
    ("the game's side (host/rp_game.c)", "host/rp_game.c", ["-I", str(ROOT / "host")], False),
    ("the renderer's side (gpu/proc/rp_stub.c)", "gpu/proc/rp_stub.c", ["-I", str(ROOT / "gpu/proc")], True),
]


def fail(why):
    print("FAIL: " + why)
    sys.exit(1)


def undefined(obj):
    out = subprocess.run(["nm", "-u", str(obj)], capture_output=True, text=True, check=True).stdout
    strong = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == "U":   # (w, v: weak, a null when missing, as the code tests)
            strong.add(parts[1])
    return strong


def main():
    if not sys.platform.startswith("linux"):
        print("SKIP: the sides are linked as Linux shared objects")
        return 0
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc or not shutil.which("nm"):
        print("SKIP: needs a C compiler and nm")
        return 0
    window_defs = (ROOT / "gpu/proc/rp_window.c").read_text(encoding="utf-8")
    scratch = Path(os.environ.get("LONGSHOT_SCRATCH", tempfile.gettempdir()))
    with tempfile.TemporaryDirectory(prefix="rp-sides-", dir=scratch if scratch.is_dir() else None) as tmp:
        tmp = Path(tmp)
        for what, src, extra, renderer in SIDES:
            obj = tmp / (Path(src).stem + ".o")
            r = subprocess.run([cc, *FLAGS, *extra, "-c", str(ROOT / src), "-o", str(obj)], capture_output=True, text=True)
            if r.returncode:
                print(r.stderr[-4000:], file=sys.stderr)
                fail("%s did not compile alone" % what)
            need = undefined(obj)
            own = sorted(s for s in need if OWN.match(s) and not (renderer and WINDOW.match(s)))
            if own:
                fail("%s calls %s, which nothing on its side defines (rp_custom.c: defined in the other side's section?)"
                     % (what, ", ".join(own)))
            if renderer:
                for s in sorted(s for s in need if WINDOW.match(s)):
                    if not re.search(r"\b%s\s*\(" % re.escape(s), window_defs):
                        fail("%s needs %s, which gpu/proc/rp_window.c does not define" % (what, s))
            stubs = tmp / (Path(src).stem + "_stubs.c")
            stubs.write_text("".join("char %s[64];\n" % s for s in sorted(need) if not OWN.match(s) or
                                     (renderer and WINDOW.match(s))), encoding="utf-8")
            sobj = tmp / (stubs.stem + ".o")
            subprocess.run([cc, "-fPIC", "-w", "-fno-builtin", "-c", str(stubs), "-o", str(sobj)], check=True)
            lib = tmp / (Path(src).stem + ".so")
            r = subprocess.run([cc, "-shared", "-nostdlib", "-Wl,--no-undefined", str(obj), str(sobj), "-o", str(lib)],
                               capture_output=True, text=True)
            if r.returncode:
                missing = sorted(set(re.findall(r"undefined reference to `([^']+)'", r.stderr)))
                print(r.stderr[-4000:], file=sys.stderr)
                fail("%s does not link alone: %s" % (what, ", ".join(missing) or "see above"))
            print("ok %s links alone (%d outside symbols stood in for)" % (what, len(need)))
    print("PASS: the game's and the renderer's sides of the split each link alone")
    return 0


if __name__ == "__main__":
    sys.exit(main())
