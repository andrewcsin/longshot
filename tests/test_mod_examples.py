"""The example mods' manifests and packages against the host's reader and resolver (no game required).

assets/modding/examples/lib-and-dependent holds a library mod, a mod that depends on it, and manifest variants that the resolver
must refuse or reorder (variants/*.json). Its cases in tests/mod_vectors/resolve.json (named "example lib-and-dependent:
...") must use exactly those files' manifests, and every one of the files must be used: this checks both, so the vectors
cannot drift from the example (test_mod_manifest.py runs them through the resolver).

With a C compiler, the two mods are also packed into .lsmod archives with Python's zipfile, as assets/modding/docs/packages.md
tells authors to, holding what `longshot-mod pack` puts in (assets/modding/packages/mod-tools/lib/pack.js: mod.json, src/ as
written, which the game compiles as it loads it, a library's mod.d.ts and the other files; not tests or the npm and
TypeScript files), so this needs no compiler. And host/mod_archive.c's driver must take them (mod.json at the root, read back byte for byte and
taken by host/mod_manifest.c, unpacked file for file), and refuse a tampered copy: one with a ".." name, one with a
name twice. No game data.

    python -I tests/test_mod_examples.py [--cc gcc]
"""
import argparse
import json
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mod_archive as archive   # noqa: E402
import test_mod_manifest as manifest   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
EXAMPLE = ROOT / "assets" / "modding" / "examples" / "lib-and-dependent"
PREFIX = "example lib-and-dependent: "


def example_manifests():
    """{path relative to the example: manifest} for both mods and every variant"""
    files = [EXAMPLE / "lib" / "mod.json", EXAMPLE / "dependent" / "mod.json"] + sorted((EXAMPLE / "variants").glob("*.json"))
    return {f.relative_to(EXAMPLE).as_posix(): json.loads(f.read_text(encoding="utf-8")) for f in files}


def check_vectors():
    failures = []
    files = example_manifests()
    used = set()
    cases = [c for c in json.loads((ROOT / "tests/mod_vectors/resolve.json").read_text(encoding="utf-8"))["cases"]
             if c["name"].startswith(PREFIX)]
    if not cases:
        failures.append("resolve.json has no %r cases" % PREFIX)
    for c in cases:
        for m in c["installed"]:
            names = [name for name, f in files.items() if f == m]
            if not names:
                failures.append("resolve %r: an installed manifest (%s %s) is none of the example's files"
                                % (c["name"], m.get("id"), m.get("version")))
            used.update(names)
    for name in sorted(set(files) - used):
        failures.append("assets/modding/examples/lib-and-dependent/%s is in no resolve.json case" % name)
    return failures


# What `longshot-mod pack` leaves out at the top of a mod's folder (LEFT_OUT in assets/modding/packages/mod-tools/lib/pack.js).
LEFT_OUT = {"test", "tests", "node_modules", "package.json", "package-lock.json", "npm-shrinkwrap.json", "yarn.lock",
            "pnpm-lock.yaml", "bun.lockb", "tsconfig.json", "longshot-env.d.ts", "mise.toml", "mise.local.toml", "types",
            "longshot-lock.json", "longshot-components.d.ts", "longshot-components.json", "longshot-ainb-schema.txt",
            "AGENTS.md", "CLAUDE.md"}


def pack_entries(folder):
    """(name, bytes) for every file `longshot-mod pack` puts in a package of a mod's folder, names relative to it with "/" """
    out = []
    for f in sorted(folder.rglob("*")):
        rel = f.relative_to(folder)
        if not f.is_file() or any(p == "node_modules" or p.startswith(".") for p in rel.parts):
            continue
        top = rel.parts[0]
        if top in LEFT_OUT or (top.startswith("tsconfig.") and top.endswith(".json")) or rel.suffix in (".tsbuildinfo", ".lsmod"):
            continue
        if top == "src" and (re.search(r"\.test\.[mc]?[jt]sx?$", rel.name) or re.search(r"\.d\.[mc]?ts$", rel.name)):
            continue   # (a test, or types only: nothing the game loads)
        out.append((rel.as_posix(), f.read_bytes()))
    return out


def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True, check=True).stdout


def check_packages(cc, tmp):
    failures = []
    reader = archive.build(cc, tmp)
    resolver = manifest.build(cc, tmp)
    for mod in ("lib", "dependent"):
        folder = EXAMPLE / mod
        m = json.loads((folder / "mod.json").read_text(encoding="utf-8"))
        entries = pack_entries(folder)
        names = [name for name, _ in entries]
        if m["entry"] not in names:
            failures.append("%s: its entry %s is not in what longshot-mod pack packs (%s): src/ holds the sources"
                            % (m["id"], m["entry"], names))
        if any(name.startswith("test/") for name in names):
            failures.append("%s: test/ would be packed: %s" % (m["id"], names))
        if not any(name.startswith("src/") for name in names):
            failures.append("%s: src/ would not be packed (the game compiles it): %s" % (m["id"], names))
        pkg = tmp / ("%s_%s.lsmod" % (m["id"].replace("/", "."), m["version"]))
        pkg.write_bytes(archive.make(entries))
        for mode in ("open", "memory"):
            lines = run(reader, mode, pkg).decode("utf-8").splitlines()
            if not lines or lines[0] != "ok %d 1 0" % len(entries):
                failures.append("%s (%s): want \"ok %d 1 0\" (a package with mod.json), got %r"
                                % (pkg.name, mode, len(entries), lines[:1]))
            listed = sorted(line.split(" ", 3)[3] for line in lines[1:] if line.startswith("entry 0 "))
            if listed != sorted(name for name, _ in entries):
                failures.append("%s (%s): lists %s" % (pkg.name, mode, listed))
        text = run(reader, "read", pkg, "mod.json")
        if text != (folder / "mod.json").read_bytes():
            failures.append("%s: mod.json read back is %r" % (pkg.name, text[:80]))
        vectors = tmp / "packed.json"
        vectors.write_text(json.dumps({"cases": [{"name": pkg.name, "valid": True, "text": text.decode("utf-8")}]}),
                           encoding="utf-8")
        said = run(resolver, "manifest", vectors).decode("utf-8").strip()
        if said != "case 0 valid":
            failures.append("%s: its mod.json is refused: %r" % (pkg.name, said))
        cache = tmp / "cache"
        cache.mkdir(exist_ok=True)
        out = run(reader, "unpack", pkg, cache).decode("utf-8").strip()
        if not out.startswith("unpacked "):
            failures.append("%s: unpack: %r" % (pkg.name, out))
        else:
            unpacked = Path(out[len("unpacked "):])
            for name, data in entries:
                if not (unpacked / name).is_file() or (unpacked / name).read_bytes() != data:
                    failures.append("%s: %s unpacked differs" % (pkg.name, name))
        tampered = [
            ("a .. name", entries + [("../escape.js", b"export {};")], 'a "." or ".." part in ../escape.js'),
            ("a name twice", entries + [(m["entry"], b"export {};")], "two entries named %s" % m["entry"]),
        ]
        for what, bad, want in tampered:
            path = tmp / ("tampered-" + pkg.name)
            path.write_bytes(archive.make(bad))
            for mode in ("open", "memory"):
                out = run(reader, mode, path).decode("utf-8", "replace").strip()
                if not out.startswith("refused ") or want not in out:
                    failures.append("%s with %s (%s): want refused with %r, got %r" % (pkg.name, what, mode, want, out))
    return failures


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    failures = check_vectors()
    if shutil.which(a.cc):
        with tempfile.TemporaryDirectory() as t:
            failures += check_packages(a.cc, Path(t))
    else:
        print("no %s: the example's resolve cases were checked, its packages not made" % a.cc)
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("the example mods: resolve.json uses their manifests; packed, they are taken, and refused when tampered with")
    return 0


if __name__ == "__main__":
    sys.exit(main())
