"""The lifted code's compiler flags stay semantics-safe: raising a chunk's or the hot list's optimization
level changes how fast the guest's C runs, never what it computes.

Every lifted chunk and the hot pieces are the same C compiled by the same compiler; the only difference between a
-O1 (light passes) chunk and a hot -O2 piece may be the optimization level itself (and the split flag and the profile).
That holds only while the flags carry no float-contraction, no fast-math and no strict-aliasing licence: -ffp-contract=off
keeps an a*b+c from becoming an FMA whose single rounding differs from the guest's two, -fno-strict-aliasing keeps the
lifted code's pointer punning defined, and any -ffast-math shape (or -Ofast) may reassociate and flush to zero.

This checks the flag surface, not the code: nx2/build.py flags()/LIGHT_FLAGS for the chunk flags, and the way the hot
pieces' flags are derived from them. It needs no compiler and no dump.

    python -I -B tests/test_lifted_flags_safe.py
"""
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import kit  # noqa: E402,F401  (a64-kit on the path, as build.py needs)
import build  # noqa: E402

# (the shapes of -ffast-math and of every float licence that changes a result)
UNSAFE = ("-ffast-math", "-Ofast", "-funsafe-math-optimizations", "-ffinite-math-only", "-fassociative-math",
          "-freciprocal-math", "-fno-signed-zeros", "-fno-trapping-math", "-fno-math-errno", "-fno-honor-nans",
          "-fno-honor-infinities", "-mrecip", "-ffast-math")
SAFE = ("-ffp-contract=off", "-fno-strict-aliasing")


def check(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def hot_like(fl):
    """The derivation nx2/build.py makes for the hot pieces' flags: the chunk flags with the level swapped"""
    return [("-" + os.environ.get("RX_HOT_OPT", "O2")) if f == "-" + build.OPT else f for f in fl]


def flags_of(level, polls=True):
    return build.flags("/gen", "/rt64", level, polls)


def main():
    base = flags_of(build.OPT)
    for f in SAFE:
        check(f in base, "build.flags(%s) carries %s (the lifted code's floats must round as the guest's)" % (build.OPT, f))
    for level in (build.OPT, "O2", "O3"):
        fl = flags_of(level)
        for bad in UNSAFE:
            check(bad not in fl, "build.flags(%s) must not carry %s: it changes what the guest computes" % (level, bad))
        for f in SAFE:
            check(f in fl, "build.flags(%s) must carry %s" % (level, f))
    # the hot derivation: only the level differs from a chunk's flags
    chunk = flags_of(build.OPT)
    hot = hot_like(chunk)
    diff = [f for f in hot if f not in chunk] + [f for f in chunk if f not in hot]
    want = sorted(["-" + build.OPT, "-" + os.environ.get("RX_HOT_OPT", "O2")])
    check(sorted(diff) == want,
          "the hot flags differ from a chunk's by the optimization level alone (%r), not: %r" % (want, diff))
    # the light passes: only optimization passes are disabled, by name, and never a semantics licence
    check(build.LIGHT_FLAGS[:1] == ["-mllvm"] and "-opt-disable=" in build.LIGHT_FLAGS[1],
          "LIGHT_FLAGS disables module passes by name (-mllvm -opt-disable=...)")
    names = build.LIGHT_FLAGS[1][len("-opt-disable="):].split(",")
    check(names and all(n.strip() for n in names), "LIGHT_FLAGS names the passes it disables")
    for n in names:
        check(n in ("ipsccp", "called-value-propagation", "globalopt", "openmp-opt", "deadargelim", "globaldce",
                    "elim-avail-extern", "rpo-function-attrs", "function-attrs", "constmerge", "cg-profile",
                    "rel-lookup-table-converter", "inline", "inliner-ml-advisor-release"),
              "LIGHT_FLAGS disables an optimization pass, not %r (a semantics option here would change results)" % n)
    print("ok")


if __name__ == "__main__":
    main()
