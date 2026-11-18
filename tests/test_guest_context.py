"""(longshot) The guest context's two definitions agree, checked on every PC (the wiki's CPU rework plan, milestone C2).

The lifted code, the host and the emulator shim all use the GuestContext of a64-kit's rt/a64.h as nx2/rtgen.py writes it
next to the lifted code (with `poll` added). The standalone game has that one definition: host/hos.h includes the same
header. The emulator-hosted DLL has a second, MkwGuestContext in nx2/rt/mkw_host.h, and nx2/rt/eden_shim.c checks the two
field by field (its SAME() static asserts and a size assert); but eden_shim.c compiles only in the DLL build, which a normal
build never makes, so a field added on one side alone went unnoticed. This writes the generated header the way the build
does (rtgen.write), then compiles eden_shim.c's own asserts, cut from it, against it and mkw_host.h, with nothing else:
a mismatch is a compile error here.

    python -I -B tests/test_guest_context.py [--cxx clang++]
"""
import argparse
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
sys.path.insert(0, os.path.join(ROOT, "tests"))
RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def fail(msg):
    raise SystemExit("guest context: " + msg)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="clang++")
    a = ap.parse_args()
    import rtgen
    import srccut
    shim = open(os.path.join(ROOT, "nx2", "rt", "eden_shim.c"), encoding="utf-8").read()
    asserts = srccut.between(shim, "#define SAME(f)", "\nstatic MkwHost host;", where="nx2/rt/eden_shim.c")
    if "SAME(poll)" not in asserts or "sizeof(GuestContext) == sizeof(MkwGuestContext)" not in asserts:
        fail("eden_shim.c's asserts no longer name poll and the size: the cut found %r" % asserts[:200])
    with tempfile.TemporaryDirectory(prefix="guest-context-") as d:
        rt64 = os.path.join(d, "rt64")
        rtgen.write(rt64)
        stubs = os.path.join(d, "gen")   # (the lift's generated headers, which a64.h includes after the context: empty here)
        os.makedirs(stubs)
        for name in ("a64_suyu.h", "a64_fpx.h"):
            open(os.path.join(stubs, name), "w").close()
        src = os.path.join(d, "check.c")
        with open(src, "w", encoding="utf-8") as f:
            f.write('#include <stddef.h>\n#include "a64.h"\n#include "mkw_host.h"\n' + asserts + "\n")
        cmd = [a.cxx, "-x", "c", "-std=gnu11", "-fsyntax-only", "-DA64_WRITE_TRACK", "-I", rt64,
               "-I", os.path.join(ROOT, "third_party", "a64-kit", "rt"), "-I", os.path.join(ROOT, "nx2", "rt"), "-I", stubs, src]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            fail("the generated GuestContext and nx2/rt/mkw_host.h's MkwGuestContext differ:\n" + (r.stderr or r.stdout)[-3000:])
    print("guest context: ok (eden_shim.c's %d field asserts and its size assert hold against the generated header)"
          % (asserts.count("SAME(") - 1))


if __name__ == "__main__":
    main()
