#!/usr/bin/env python3
"""The game module's write marks start on a page (host/a64_dirty_align.c), as build-compile builds them.

builder/rt/a64_rt.c defines a64_dirty as a plain tentative definition, and builder/rt is part of the lifter's key, so it
is left as it is. build-compile compiles a64_rt.c with -fcommon on Linux and adds host/a64_dirty_align.c, which defines
the same common symbol aligned to a page; the linker merges the two at the larger alignment. Here the lift's runtime
(a64_rt.c, a64_module.c) and the placement unit are compiled with the module's flags and linked into a shared
object, as the game module is. readelf must then show a64_dirty at a page's start, so the renderer's own process can
share the whole table (host/rp_game.c rp_game_map_dirty), with no end page left the game's. Linux only; needs clang,
ld.lld and readelf.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RT = ROOT / "builder" / "rt"
MODULE = ["-fPIC", "-fvisibility=hidden", "-DA64_GAME_MODULE"]
BASE = ["-O2", "-g0", "-Wno-everything", "-ffunction-sections", "-I", str(RT)]


def address(lib):
    out = subprocess.run(["readelf", "-sW", str(lib)], capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 8 and parts[7] == "a64_dirty" and parts[6] != "UND":
            return int(parts[1], 16)
    return None


def main():
    if not sys.platform.startswith("linux"):
        print("SKIP: the module's placement is Linux's")
        return 0
    if not shutil.which("clang") or not shutil.which("ld.lld") or not shutil.which("readelf"):
        print("SKIP: needs clang, ld.lld and readelf")
        return 0
    plan = (ROOT / "builder/crates/build-compile/src/plan.rs").read_text(encoding="utf-8")
    if '"-fcommon"' not in plan or '"host/a64_dirty_align.c"' not in plan:
        print("FAIL: build-compile no longer compiles a64_rt.c with -fcommon and host/a64_dirty_align.c beside it")
        return 1
    scratch = Path(os.environ.get("LONGSHOT_SCRATCH", tempfile.gettempdir()))
    with tempfile.TemporaryDirectory(prefix="dirty-align-", dir=scratch if scratch.is_dir() else None) as tmp:
        tmp = Path(tmp)
        units = [(RT / "a64_rt.c", ["-fcommon"]), (RT / "a64_module.c", []), (ROOT / "host/a64_dirty_align.c", [])]
        objs = []
        for src, extra in units:
            o = tmp / (src.stem + ".o")
            subprocess.run(["clang", *BASE, *MODULE, *extra, "-c", str(src), "-o", str(o)], check=True)
            objs.append(str(o))
        lib = tmp / "module.so"
        subprocess.run(["clang", "-shared", "-fuse-ld=lld", *objs, "-o", str(lib), "-Wl,--unresolved-symbols=ignore-all"],
                       check=True)
        at = address(lib)
        if at is None:
            print("FAIL: the module has no a64_dirty")
            return 1
        if at % 4096:
            print("FAIL: a64_dirty at %#x, not on a page" % at)
            return 1
        print("ok a64_dirty at %#x, a page's start" % at)
    print("PASS: the game module's write marks start on a page, a64_rt.c as it is")
    return 0


if __name__ == "__main__":
    sys.exit(main())
