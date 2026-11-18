"""The emission guide's census over a program cache (gpu/vk/rt_guide_emission.h): every fragment module of longshot_programs.bin goes through the guide patch (gpu/vk/tests/rt_guide_emission_census.cpp)
and the totals say how many lit programs store their emission term and why the others do not. Game data stays local: only keys and counts are printed.

python -I scripts/guide_emission_census.py "<cache>/longshot_programs.bin" [--cxx clang++] [--list] [--limit N]
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import validate_spirv as vs  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("cache")
    ap.add_argument("--cxx", default="clang++")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--dump", help="a folder: the first --dump-count modules that store an emission term are written there, patched and original (spirv-val them)")
    ap.add_argument("--dump-count", type=int, default=40)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        mods = os.path.join(tmp, "modules.bin")
        n = 0
        with open(mods, "wb") as out:
            for key, kind, data in vs.records(args.cache, lambda k, kd: kd != vs.FALLBACK):
                for _nvn, vk, spirv in vs.stages(data):
                    if vk != 0x10:
                        continue
                    out.write(struct.pack("<QI", key, len(spirv) // 4) + spirv)
                    n += 1
                if args.limit and n >= args.limit:
                    break
        exe = os.path.join(tmp, "census.exe")
        src = os.path.join(ROOT, "gpu", "vk", "tests", "rt_guide_emission_census.cpp")
        r = subprocess.run([args.cxx, "-std=c++20", "-O2", "-I" + os.path.join(ROOT, "gpu", "vk"), src, "-o", exe], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            raise SystemExit("did not build:\n" + r.stdout)
        extra = ["--list"] if args.list else ["--dump", args.dump, str(args.dump_count)] if args.dump else []
        subprocess.run([exe, mods] + extra, check=True, env=dict(os.environ, RX_VK_RT_GUIDE_EMISSION="1"))


if __name__ == "__main__":
    main()
