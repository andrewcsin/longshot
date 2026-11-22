"""A mod's id in the build's lists, native_mods.txt and mod_sites.txt (nx2/native_mods.py, nx2/mod_sites.py), game-free
(audit N13): the game reads each as tab-separated rows, one a line (host/modapi/native.c, host/modapi/hooks.c), so an id
holding a line break or a tab would write rows of its own, a native library loaded as another mod's accepted code or
another mod's sites held back. Checked: the finders take a mod only when its manifest's id is one the game's grammar takes
(host/mod_manifest.c mod_id_valid: owner/name, a-z, 0-9 and one of - _ . between them), a folder's and a package's alike;
each list's writer leaves out a row whose id is not one, or whose hash holds a separator; a good id's row is written as
before.

    python -I tests/test_mod_list_ids.py
"""
import json
import os
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import mod_sites  # noqa: E402
import native_mods  # noqa: E402

HASH = "sha256:" + "0" * 64
VICTIM = "mooki/victim"
EVIL = "a/evil\n%s\t%s\tbuilt\tmods/evil/native/evil.so\tx" % (VICTIM, HASH)
failures = []


def check(what, got, want):
    if got != want:
        failures.append("%s: got %r, want %r" % (what, got, want))


def rows_of(path):
    with open(path, encoding="utf-8") as f:
        return [line.split("\t") for line in f.read().splitlines()[1:]]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        mods = tmp / "mods"
        for folder, ident in (("evil", EVIL), ("tabbed", "a/x\ty"), ("upper", "A/Upper"), ("good", "a/good"),
                              ("noslash", "nonamespace")):
            (mods / folder / "native").mkdir(parents=True)
            (mods / folder / "mod.json").write_text(json.dumps({"id": ident, "permissions": ["native", "hooks.unsafe"]}),
                                                    encoding="utf-8")
            (mods / folder / "native" / "a.c").write_text("int x;\n", encoding="utf-8")
            (mods / folder / mod_sites.TABLE).write_text("", encoding="utf-8")
        with zipfile.ZipFile(mods / "evilpkg.lsmod", "w") as z:
            z.writestr("mod.json", json.dumps({"id": EVIL.replace("a/evil", "b/evil"), "permissions": ["native"]}))
            z.writestr("native/a.c", "int x;\n")
        with zipfile.ZipFile(mods / "goodpkg.lsmod", "w") as z:
            z.writestr("mod.json", json.dumps({"id": "b/good", "permissions": ["native"]}))
            z.writestr("native/a.c", "int x;\n")

        found = sorted(f[2] for f in mod_sites.find(str(mods)))
        check("the folders with sites.toml whose ids the game takes", found, ["a/good"])
        found = sorted(f[2] for f in native_mods.packed(str(mods), log=lambda *_: None) if f[2])
        check("the packages with native/ whose ids the game takes", found, ["b/good"])

        # the writers: a row whose id is not one, or whose hash holds a separator, is left out; the rest as before
        out = tmp / "native_mods.txt"
        native_mods.write_list([(EVIL, HASH, "built", "mods_native/evil.so", "n"), ("a/good", HASH, "built", "mods_native/good.so", "a\tb"),
                                ("a/bad", HASH + "\n" + VICTIM, "built", "x.so", "")], str(out))
        rows = rows_of(out)
        check("native_mods.txt's rows", [r[0] for r in rows], ["a/good"])
        check("native_mods.txt's good row", rows[0] if rows else None, ["a/good", HASH, "built", "mods_native/good.so", "a b"])
        out = tmp / "mod_sites.txt"
        mod_sites.write_list([], str(out), left=[{"id": EVIL, "hash": HASH, "why": "w"}, {"id": "a/good", "hash": HASH, "why": "w"}])
        check("mod_sites.txt's rows", [r[0] for r in rows_of(out)], ["a/good"])
        mod_sites.add_left(str(out), [{"id": "a/x\ty", "hash": HASH, "why": "w", "take": False},
                                      {"id": "c/good", "hash": HASH, "why": "w", "take": False}])
        check("mod_sites.txt's rows after add_left", [r[0] for r in rows_of(out)], ["a/good", "c/good"])
        check("no row names the victim", any(VICTIM in line for line in out.read_text(encoding="utf-8").splitlines()), False)

    for f in failures:
        print("FAIL: " + f)
    if failures:
        raise SystemExit(1)
    print("PASS: a mod's id in native_mods.txt and mod_sites.txt: the finders take only ids the game takes, and the writers "
          "leave out a row that would break the list's lines")


if __name__ == "__main__":
    main()
