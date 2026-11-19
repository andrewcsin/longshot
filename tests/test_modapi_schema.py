"""The modding API's generated files match its schema (no game required): host/modapi/longshot_api.h, longshot.d.ts,
the fake game's schema.json, the reference, the permission table and the guide's generated blocks are what
`python -I modapi/generate.py` makes from modapi/schema/*.toml now, and the header compiles as C and as C++, with and
without LSAPI_IMPLEMENTATION, with no warning (docs/modding/api-schema.md). The generator's check also compares
the fake game's services.js with the schema, as text. With Node 22 or later on the PATH, every example mod's tests run in
the fake game (`longshot-mod test` in each folder of modapi/examples with a mod.json, docs/modding/examples.md); without
it that part is skipped and says so.

python -I -B tests/test_modapi_schema.py [--cxx COMPILER]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "host" / "modapi" / "longshot_api.h"


def check_generated():
    r = subprocess.run([sys.executable, "-I", "-B", str(ROOT / "modapi" / "generate.py"), "--check"],
                       capture_output=True, text=True, encoding="utf-8")
    if r.returncode != 0:
        raise SystemExit("FAIL: the modding API's generated files do not match its schema:\n" + r.stdout + r.stderr)
    print(r.stdout.strip())


def c_driver(cxx):
    """The C driver beside a C++ one (clang++ -> clang, g++ -> gcc), or None: clang++ -x c warns."""
    base = os.path.basename(cxx)
    for plus, plain in (("clang++", "clang"), ("g++", "gcc"), ("c++", "cc")):
        if base.endswith(plus) or base.endswith(plus + ".exe"):
            cc = os.path.join(os.path.dirname(cxx), base.replace(plus, plain, 1))
            return cc if shutil.which(cc) else None
    return None


def check_compiles(cxx):
    with tempfile.TemporaryDirectory(prefix="longshot-modapi-") as tmp:
        decl = os.path.join(tmp, "decl.c")
        impl = os.path.join(tmp, "impl.c")
        include = HEADER.as_posix()
        with open(decl, "w", encoding="utf-8") as fh:
            fh.write('#include "%s"\n' % include)
        with open(impl, "w", encoding="utf-8") as fh:
            fh.write('#define LSAPI_IMPLEMENTATION\n#include "%s"\n' % include)
        cc = c_driver(cxx)
        for driver, lang, std in ((cc, "c", "-std=c11"), (cxx, "c++", "-std=c++17")):
            if driver is None:
                print("(no C driver beside %s: the header is compiled as C++ only)" % cxx)
                continue
            for src in (decl, impl):
                cmd = [driver, "-x", lang, std, "-Wall", "-Wextra", "-Werror", "-fsyntax-only", src]
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    raise SystemExit("FAIL: %s\n%s%s" % (" ".join(cmd), r.stdout, r.stderr))
    print("PASS: host/modapi/longshot_api.h compiles as C11 and C++17, with and without LSAPI_IMPLEMENTATION")


def example_mods():
    """Every example mod's folder: those under modapi/examples with a mod.json (lib-and-dependent holds two)"""
    examples = ROOT / "modapi" / "examples"
    return sorted(f.parent for f in examples.rglob("mod.json") if "node_modules" not in f.relative_to(examples).parts)


def check_examples():
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the examples' tests in the fake game did not run")
        return
    r = subprocess.run([node, "--version"], capture_output=True, text=True)
    try:
        major = int(r.stdout.strip().lstrip("v").split(".")[0])
    except ValueError:
        major = 0
    if major < 22:
        print("SKIP: node %s is older than 22: the examples' tests in the fake game did not run" % r.stdout.strip())
        return
    mods = example_mods()
    if not any(m.name == "heart-log" for m in mods):
        raise SystemExit("FAIL: no modapi/examples/heart-log/mod.json: the examples were not found")
    failed = []
    for mod in mods:
        cmd = [node, str(ROOT / "modapi" / "packages" / "mod-tools" / "bin" / "longshot-mod.js"), "test", str(mod)]
        r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", timeout=300)
        if r.returncode != 0:
            failed.append("%s:\n%s%s" % (mod.relative_to(ROOT).as_posix(), r.stdout, r.stderr))
        else:
            print(r.stdout.strip())
    if failed:
        raise SystemExit("FAIL: example mods' tests in the fake game:\n" + "\n".join(failed))
    print("PASS: the tests of %d example mods pass in the fake game" % len(mods))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", help="a C++ compiler driver (g++, clang++) to compile the header with")
    args = ap.parse_args()
    check_generated()
    check_examples()
    if args.cxx:
        check_compiles(args.cxx)


if __name__ == "__main__":
    main()
