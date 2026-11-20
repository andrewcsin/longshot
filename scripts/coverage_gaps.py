"""What no game-free check names: the switches of gpu/vk/switches.def, the source folders (modules) and their files, and
the feature folders with no tests/ of their own. A map of where tests are missing, to pick the next one to write: a
compass, not a gate (nothing fails on it).

    python -I -B scripts/coverage_gaps.py                 a summary: switches by kind, folders, the largest files no test names
    python -I -B scripts/coverage_gaps.py --all           every switch and file no test names
    python -I -B scripts/coverage_gaps.py --json FILE     all of it as JSON (the dashboard reads this)

"Named" is by text, as tests/run_all.py --changed picks checks: a test names a source file by its path, its file name or
(a .py) the module it imports, and a switch by its name. That a test names something does not prove it tests it well,
and a file a test only reaches through another (a header the named .cpp includes) counts as unnamed: the numbers are
where to look, not a coverage measurement. The tests are every file under tests/, nx2/test_*.py and every file under a
tests/ folder in gpu/, host/ and nx2/ (where a feature's own tests go).

A source folder is a module here: gpu/vk is one today, and each feature moved into a folder of its own
(gpu/vk/<feature>/) becomes a row of its own, with whether it has a tests/ of its own. Vendored code (VENDORED) and
generated SPIR-V headers (*_spv.h) are left out.
"""
import argparse
import json
import os
import re
import subprocess
import sys
from collections import defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE_ROOTS = ("gpu", "host", "nx2")
SOURCE_EXT = (".c", ".cpp", ".h", ".hpp", ".inl", ".def", ".py")
TEST_EXT = SOURCE_EXT + (".cs", ".hlsl", ".comp", ".frag", ".vert", ".txt", ".json", ".toml")
# (code from other projects, kept as it came: its tests are its upstream's)
VENDORED = ("gpu/compat", "gpu/vk/compat", "gpu/vk/eden", "gpu/vk/sirit", "nx2/prompt_faces")
SKIP_DIRS = {"third_party", "__pycache__", "build-linux", "build-windows", "_deps"}
SWITCHES = "gpu/vk/switches.def"   # (the switches' own section: not a source file in the list)
KIND_ORDER = ("player", "attempt", "kill", "hw", "tune", "diag")
THIN_TESTS, THIN_LINES = 1, 300   # (a file of this many lines or more that at most this many tests name: thinly tested)

ROW = re.compile(r'^SW\(((?:RX|HOS|LONGSHOT)_[A-Z0-9_]+), (\w+), (\w+), "((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\)$')
SWITCH = re.compile(r"\b(?:RX|HOS|LONGSHOT)_[A-Z0-9_]+\b")
BASENAME = re.compile(r"\b[\w-]+\.(?:cpp|hpp|inl|def|py|c|h)\b")
ROOTED = re.compile(r"\b(?:gpu|host|nx2|tests)/[\w./-]*?[\w-]+\.(?:cpp|hpp|inl|def|py|c|h)\b")
IMPORT = re.compile(r"^\s*(?:from\s+([\w.]+)\s+import|import\s+([\w., ]+))", re.M)


def walk(root, top):
    for d, dirs, files in os.walk(os.path.join(root, top)):
        dirs[:] = sorted(x for x in dirs if x not in SKIP_DIRS)
        for f in sorted(files):
            yield os.path.relpath(os.path.join(d, f), root).replace(os.sep, "/")


def in_tests_folder(rel):
    return "/tests/" in "/" + rel


def is_test(rel):
    """A file of the checks: tests/..., nx2/test_*.py, or under a tests/ folder of gpu/, host/ or nx2/"""
    return rel.startswith("tests/") or in_tests_folder(rel) or (rel.startswith("nx2/") and
                                                               os.path.basename(rel).startswith("test_"))


def vendored(rel):
    return any(rel == v or rel.startswith(v + "/") for v in VENDORED)


def read(root, rel):
    with open(os.path.join(root, rel), encoding="utf-8", errors="replace") as f:
        return f.read()


def collect(root):
    """(sources [rel], tests [rel])"""
    sources, tests = [], []
    for top in ("tests",) + SOURCE_ROOTS:
        if not os.path.isdir(os.path.join(root, top)):
            continue
        for rel in walk(root, top):
            if is_test(rel):
                if rel.endswith(TEST_EXT):
                    tests.append(rel)
            elif rel.endswith(SOURCE_EXT) and not rel.endswith("_spv.h") and not vendored(rel) and rel != SWITCHES:
                sources.append(rel)
    return sources, tests


def names_in_tests(root, tests):
    """What the tests name: {"paths": set, "basenames": set, "modules": set, "switches": set}, and for each source path
    or file name, how many tests name it ({name: count})"""
    paths, bases, modules, switches = set(), set(), set(), set()
    count = defaultdict(int)
    for rel in tests:
        text = read(root, rel)
        here = set()
        for p in ROOTED.findall(text):
            paths.add(p)
            here.add(p)
        for b in BASENAME.findall(text):
            bases.add(b)
            here.add(b)
        if rel.endswith(".py"):
            for a, b in IMPORT.findall(text):
                for name in (a or b).split(","):
                    name = name.strip().split(" ")[0]
                    if name:
                        modules.add(name.split(".")[-1])
                        modules.add(name)
                        here.add("import:" + name.split(".")[-1])
        for s in SWITCH.findall(text):
            switches.add(s)
            here.add("switch:" + s)
        for h in here:
            count[h] += 1
    return {"paths": paths, "basenames": bases, "modules": modules, "switches": switches}, count


def named_by(src, names):
    base = os.path.basename(src)
    if src in names["paths"]:
        return "path"
    if base in names["basenames"]:
        return "name"
    if src.endswith(".py") and base[:-3] in names["modules"]:
        return "import"
    return None


def tests_naming(src, count):
    base = os.path.basename(src)
    n = max(count.get(src, 0), count.get(base, 0))
    if src.endswith(".py"):
        n = max(n, count.get("import:" + base[:-3], 0))
    return n


def switch_rows(root):
    path = os.path.join(root, "gpu", "vk", "switches.def")
    rows = []
    if not os.path.exists(path):
        return rows
    for line in read(root, "gpu/vk/switches.def").splitlines():
        m = ROW.match(line.strip())
        if m:
            rows.append({"name": m.group(1), "kind": m.group(2), "type": m.group(3), "default": m.group(4)})
    return rows


def folder_of(rel):
    return os.path.dirname(rel) or "."


def has_own_tests(root, folder, tests):
    prefix = folder + "/tests/"
    return sum(1 for t in tests if t.startswith(prefix) and os.path.basename(t).startswith("test_") and t.endswith(".py"))


def lines_of(root, rel):
    with open(os.path.join(root, rel), "rb") as f:
        return f.read().count(b"\n")


def report(root):
    sources, tests = collect(root)
    names, count = names_in_tests(root, tests)
    files = []
    for src in sources:
        how = named_by(src, names)
        files.append({"path": src, "folder": folder_of(src), "lines": lines_of(root, src), "named": how,
                      "tests": tests_naming(src, count) if how else 0})
    folders = []
    by_folder = defaultdict(list)
    for f in files:
        by_folder[f["folder"]].append(f)
    for folder in sorted(by_folder):
        fs = by_folder[folder]
        lines = sum(f["lines"] for f in fs)
        named_lines = sum(f["lines"] for f in fs if f["named"])
        folders.append({"folder": folder, "files": len(fs), "named_files": sum(1 for f in fs if f["named"]),
                        "lines": lines, "named_lines": named_lines, "own_tests": has_own_tests(root, folder, tests)})
    rows = switch_rows(root)
    for r in rows:
        r["named"] = r["name"] in names["switches"]
        r["tests"] = count.get("switch:" + r["name"], 0)
    try:
        commit = subprocess.run(["git", "-C", root, "rev-parse", "--short=8", "HEAD"], capture_output=True,
                                text=True).stdout.strip() or None
    except OSError:
        commit = None
    return {"commit": commit, "tests": len(tests), "switches": rows, "folders": folders, "files": files}


def pct(a, b):
    return "%3d%%" % (100 * a // b) if b else "   -"


def kind_rank(kind):
    return KIND_ORDER.index(kind) if kind in KIND_ORDER else len(KIND_ORDER)


def print_report(r, everything=False, out=None):
    w = (out or sys.stdout).write
    sw = r["switches"]
    w("Named by a test, by text (scripts/coverage_gaps.py's docstring: a map, not a measurement), at %s, %d test files\n\n"
      % (r["commit"] or "?", r["tests"]))
    named = sum(s["named"] for s in sw)
    w("== switches (gpu/vk/switches.def): %d of %d named by a test (%s)\n" % (named, len(sw), pct(named, len(sw)).strip()))
    kinds = sorted({s["kind"] for s in sw}, key=kind_rank)
    for k in kinds:
        ks = [s for s in sw if s["kind"] == k]
        n = sum(s["named"] for s in ks)
        w("  %-8s %4d of %4d  %s\n" % (k, n, len(ks), pct(n, len(ks))))
    gaps = sorted((s for s in sw if not s["named"]), key=lambda s: (kind_rank(s["kind"]), s["name"]))
    shown = gaps if everything else [s for s in gaps if s["kind"] in ("player", "attempt", "kill")][:40]
    if shown:
        w("  no test names%s:\n" % ("" if everything else " (player, attempt and kill switches first; --all for every one)"))
        for s in shown:
            w("    %-8s %-36s %s\n" % (s["kind"], s["name"], s["default"][:70]))
    w("\n== source folders (modules): files and lines a test names, and their own tests/\n")
    w("  %-34s %6s %8s %10s %7s  %s\n" % ("folder", "files", "named", "lines", "named", "own tests/"))
    for f in sorted(r["folders"], key=lambda f: -f["lines"]):
        w("  %-34s %6d %8s %10d %7s  %s\n" % (f["folder"], f["files"], "%d" % f["named_files"], f["lines"],
                                              pct(f["named_lines"], f["lines"]),
                                              "%d test files" % f["own_tests"] if f["own_tests"] else "none"))
    thin = sorted((f for f in r["files"] if f["named"] and f["tests"] <= THIN_TESTS and f["lines"] >= THIN_LINES),
                  key=lambda f: -f["lines"])
    w("\n== large files only one test names: %d files of %d lines or more, %d lines%s\n" % (
        len(thin), THIN_LINES, sum(f["lines"] for f in thin), "" if everything else " (the 20 largest)"))
    for f in (thin if everything else thin[:20]):
        w("  %7d  %s\n" % (f["lines"], f["path"]))
    unnamed = sorted((f for f in r["files"] if not f["named"]), key=lambda f: -f["lines"])
    shown = unnamed if everything else unnamed[:30]
    w("\n== source files no test names: %d of %d, %d lines%s\n" % (
        len(unnamed), len(r["files"]), sum(f["lines"] for f in unnamed),
        "" if everything else " (the 30 largest; --all for every one)"))
    for f in shown:
        w("  %7d  %s\n" % (f["lines"], f["path"]))


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--json", metavar="FILE", help="write the whole report as JSON")
    p.add_argument("--all", action="store_true", help="list every switch and file no test names")
    p.add_argument("--root", default=ROOT, help=argparse.SUPPRESS)   # (a checkout; the test's scratch tree)
    a = p.parse_args(argv)
    r = report(a.root)
    if a.json:
        with open(a.json, "w", encoding="utf-8", newline="\n") as f:
            json.dump(r, f, indent=1)
            f.write("\n")
    for stream in (sys.stdout,):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")
    print_report(r, a.all)
    return 0


if __name__ == "__main__":
    sys.exit(main())
