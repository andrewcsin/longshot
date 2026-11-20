"""The modding API's generated files match its schema (no game required): host/modapi/longshot_api.h, longshot.d.ts,
the fake game's schema.json, the reference, the permission table and the guide's generated blocks are what
`python -I modapi/generate.py` makes from modapi/schema/*.toml now, and the header compiles as C and as C++, with and
without LSAPI_IMPLEMENTATION, with no warning (docs/modding/api-schema.md). The generator's check also compares
the fake game's services.js with the schema, as text. With Node 22 or later on the PATH, every example mod's tests run in
the fake game (`longshot-mod test` in each folder of modapi/examples with a mod.json, docs/modding/examples.md); without
it that part is skipped and says so. The examples are all TypeScript (a UI in TSX), pinned to TypeScript 7
(devDependencies "typescript": "7.0.2"). Each commits its dist/ (what the game, tests/test_modrt.py and the other checks
load with no compiler), which must match a fresh build of its src/ (`longshot-mod build --check`, run first), compared
byte for byte when the compiler that made it is the one here; then `longshot-mod test` builds it and runs its tests
against the built dist/ (and a dist/ that build wrote otherwise is put back as committed). The compiler is tsc (modapi/packages/mod-tools/lib/compile.js): the example's own (`npm install`
in its folder), else LONGSHOT_TSC (the path of a tsc: `npm install --save-dev typescript@7.0.2` in any folder, then its
node_modules/.bin/tsc), else a tsc on the PATH; with none, Node's type stripping (Node 22.13 or later; it has no JSX),
and an example it cannot compile is skipped, saying so (exit 77).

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
    """Every example mod's folder: those under modapi/examples with a mod.json (lib-and-dependent holds two), and the
    system mods'"""
    examples = ROOT / "modapi" / "examples"
    found = [f.parent for f in examples.rglob("mod.json") if "node_modules" not in f.relative_to(examples).parts]
    # (and the system mods, modapi/system/<name>: Longshot's own, tested the same way: docs/modding/system-mods.md)
    found += [f.parent for f in (ROOT / "modapi" / "system").glob("*/mod.json")]
    return sorted(found)


def dist_files(mod):
    """{path relative to dist/: bytes} of a mod's dist/ ({} without one)"""
    dist = mod / "dist"
    return {p.relative_to(dist).as_posix(): p.read_bytes() for p in sorted(dist.rglob("*")) if p.is_file()} \
        if dist.is_dir() else {}


def restore_dist(mod, files):
    dist = mod / "dist"
    shutil.rmtree(dist, ignore_errors=True)
    for rel, data in files.items():
        (dist / rel).parent.mkdir(parents=True, exist_ok=True)
        (dist / rel).write_bytes(data)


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
    skipped = []
    tool = str(ROOT / "modapi" / "packages" / "mod-tools" / "bin" / "longshot-mod.js")
    for mod in mods:
        rel = mod.relative_to(ROOT).as_posix()
        steps = []
        if (mod / "dist").is_dir() and (mod / "src").is_dir():   # (before test, whose build writes dist/)
            steps.append(["build", "--check", str(mod)])
        steps.append(["test", str(mod)])
        committed = dist_files(mod)
        for step in steps:
            r = subprocess.run([node, tool] + step, capture_output=True, text=True, encoding="utf-8", timeout=300)
            if step[0] == "test" and dist_files(mod) != committed:
                # (test's build wrote dist/ with another compiler than the one that made it: put the committed one back)
                restore_dist(mod, committed)
            if r.returncode == 77:   # (TypeScript, and no compiler here: it says what to install)
                skipped.append("%s (%s): %s" % (rel, step[0], (r.stdout + r.stderr).strip().splitlines()[-1]))
            elif r.returncode != 0:
                failed.append("%s (longshot-mod %s):\n%s%s" % (rel, " ".join(step[:-1]), r.stdout, r.stderr))
            else:
                print(r.stdout.strip())
    for s in skipped:
        print("SKIP:", s)
    if failed:
        raise SystemExit("FAIL: example mods in the fake game:\n" + "\n".join(failed))
    print("PASS: the example mods pass in the fake game (%d mods%s)"
          % (len(mods), ", %d steps skipped for want of a TypeScript compiler" % len(skipped) if skipped else ""))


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
