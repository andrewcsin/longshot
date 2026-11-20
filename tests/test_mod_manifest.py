"""mod.json and the dependency resolver (host/mod_json.c, host/mod_manifest.c, host/mod_resolve.c) against the shared
vectors in tests/mod_vectors: which manifests are taken and which field refuses the others, and which enabled mods load,
in which order, and why the rest do not. The launcher's C# resolver passes the same files, so the game and the launcher
decide alike (docs/modding/manifest.md).

Also: the vector files are what this test reads them as (every case named, every reason code one the C code has), and
docs/modding/manifest.md names every reason code, and mod.json takes every permission the API's schema has
(modapi/schema/api.toml: a permission the schema adds and host/mod_manifest.c does not know stops every mod asking for it).

    python -I tests/test_mod_manifest.py [--cc gcc]
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
VECTORS = ROOT / "tests" / "mod_vectors"


def build(cc, out):
    exe = out / ("mod_resolve_test" + (".exe" if os.name == "nt" else ""))
    subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Werror=implicit-function-declaration", "-I", str(ROOT / "host"),
                    str(ROOT / "tests/mod_resolve_test.c"), str(ROOT / "host/mod_json.c"), str(ROOT / "host/mod_manifest.c"),
                    str(ROOT / "host/mod_resolve.c"), "-o", str(exe)], check=True)
    return exe


def reason_codes():
    header = (ROOT / "host/mod_manifest.h").read_text(encoding="utf-8")
    return re.findall(r'X\(\w+, "([a-z-]+)"\)', header)


def check_files():
    failures = []
    codes = set(reason_codes())
    doc = (ROOT / "docs/modding/manifest.md").read_text(encoding="utf-8")
    for code in sorted(codes):
        if "`%s`" % code not in doc:
            failures.append("docs/modding/manifest.md does not explain the reason %s" % code)
    for name in ("manifest", "resolve"):
        data = json.loads((VECTORS / (name + ".json")).read_text(encoding="utf-8"))
        names = [c["name"] for c in data["cases"]]
        if len(set(names)) != len(names):
            failures.append("%s.json: two cases with one name" % name)
        if name == "resolve":
            for c in data["cases"]:
                for o in c["off"]:
                    if o["reason"] not in codes:
                        failures.append("%s: %s is no reason code of host/mod_manifest.h" % (c["name"], o["reason"]))
    manifest_c = (ROOT / "host/mod_manifest.c").read_text(encoding="utf-8")
    taken = set(re.findall(r'"([^"]+)"', between(manifest_c, "static const char *const PERMISSIONS[] = {", "};")))
    with open(ROOT / "modapi/schema/api.toml", "rb") as f:
        schema = [p["name"] for p in tomllib.load(f)["permission"]]
    # (and the two it takes by their pattern, permission_known: ui.<surface>, and net:<origin> for one origin)
    patterned = {n for n in schema if re.fullmatch(r"ui\.[a-z][a-z0-9_]*", n)} | {"net:<origin>"}
    for name in schema:
        if name not in taken and name not in patterned:
            failures.append("modapi/schema/api.toml's permission %s is not one host/mod_manifest.c takes in mod.json" % name)
    return failures


def check_manifests(exe):
    cases = json.loads((VECTORS / "manifest.json").read_text(encoding="utf-8"))["cases"]
    out = subprocess.run([str(exe), "manifest", str(VECTORS / "manifest.json")], capture_output=True, check=True)
    got = {}
    for line in out.stdout.decode("utf-8").splitlines():
        m = re.match(r"case (\d+) (valid|invalid ([^\t]*)\t(.*))$", line)
        got[int(m.group(1))] = (m.group(2) == "valid", m.group(3), m.group(4))
    failures = []
    for i, c in enumerate(cases):
        valid, field, why = got.get(i, (None, None, None))
        if c["valid"] and not valid:
            failures.append("manifest %r: want valid, refused (%s)" % (c["name"], why))
        elif not c["valid"] and (valid or field != c["field"]):
            failures.append("manifest %r: want refused at %r, got %s" % (c["name"], c["field"],
                                                                         "valid" if valid else "%r (%s)" % (field, why)))
    return failures


def check_resolver(exe):
    cases = json.loads((VECTORS / "resolve.json").read_text(encoding="utf-8"))["cases"]
    out = subprocess.run([str(exe), "resolve", str(VECTORS / "resolve.json")], capture_output=True, check=True)
    order, off, bad = {}, {}, []
    for line in out.stdout.decode("utf-8").splitlines():
        words = line.split()
        n = int(words[1])
        if words[2] == "order":
            order[n] = words[3:]
        elif words[2] == "off":
            off.setdefault(n, []).append({"id": words[3], "reason": words[4], "other": None if words[5] == "-" else words[5]})
        else:
            bad.append(line)
    failures = ["resolve: " + b for b in bad]
    for i, c in enumerate(cases):
        if order.get(i) != c["order"]:
            failures.append("resolve %r: order %s, want %s" % (c["name"], order.get(i), c["order"]))
        if off.get(i, []) != c["off"]:
            failures.append("resolve %r: off %s, want %s" % (c["name"], off.get(i, []), c["off"]))
    return failures


def check_large(exe, tmp):
    """Many keys and long lists are read in about linear time (duplicates found by sorting, not each against every earlier
    one), and more than 4096 values in one object or array are refused"""
    base = {"id": "a/b", "name": "x", "version": "1.0.0"}
    many = dict(base, **{"k%05d" % i: i for i in range(4090)})
    dup_text = json.dumps(many)[:-1] + ', "k00000": 1}'
    perms = dict(base, claims=["c%05d" % i for i in range(4096)])
    perms_dup = dict(base, claims=["c%05d" % i for i in range(4095)] + ["c00000"])
    cases = [
        {"name": "4093 keys", "valid": True, "text": json.dumps(many)},
        {"name": "4093 keys, one twice", "valid": False, "field": "", "text": dup_text},
        {"name": "4097 keys", "valid": False, "field": "", "text": json.dumps(dict(many, **{"z%d" % i: 0 for i in range(4)}))},
        {"name": "4096 claims", "valid": True, "manifest": perms},
        {"name": "4096 claims, one twice", "valid": False, "field": "claims", "manifest": perms_dup},
        {"name": "4097 claims", "valid": False, "field": "", "manifest": dict(base, claims=["c%05d" % i for i in range(4097)])},
        {"name": "a 4097-value array in an unknown field", "valid": False, "field": "",
         "manifest": dict(base, extra=list(range(4097)))},
    ]
    path = tmp / "large.json"
    path.write_text(json.dumps({"cases": cases}), encoding="utf-8")
    started = time.monotonic()
    out = subprocess.run([str(exe), "manifest", str(path)], capture_output=True, check=True).stdout.decode("utf-8")
    took = time.monotonic() - started
    failures = []
    got = {}
    for line in out.splitlines():
        m = re.match(r"case (\d+) (valid|invalid ([^\t]*)\t(.*))$", line)
        got[int(m.group(1))] = (m.group(2) == "valid", m.group(3), m.group(4))
    for i, c in enumerate(cases):
        valid, field, why = got.get(i, (None, None, None))
        if c["valid"] != bool(valid) or (not c["valid"] and field != c["field"]):
            failures.append("large %r: got %s %r (%s)" % (c["name"], "valid" if valid else "invalid", field, why))
    if "twice" not in (got.get(1) or (0, 0, ""))[2] or "more than 4096 values" not in (got.get(2) or (0, 0, ""))[2]:
        failures.append("large: the reasons do not say what is wrong: %r" % out)
    if took > 5:
        failures.append("large: %.1f s for seven manifests of a few thousand keys (quadratic again?)" % took)
    return failures


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    failures = check_files()
    if shutil.which(a.cc):
        with tempfile.TemporaryDirectory() as t:
            exe = build(a.cc, Path(t))
            failures += check_manifests(exe) + check_resolver(exe) + check_large(exe, Path(t))
    else:
        print("no %s: the vectors were checked, not run" % a.cc)
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("mod.json and the resolver: the shared vectors pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
