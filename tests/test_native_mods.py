"""Native source mods (Modding API spec 8.6; nx2/native_mods.py, host/modapi/native_core.c, host/modapi/native/longshot_native.h;
assets/modding/docs/native.md), game-free:

  - the build: assets/modding/examples/native-hello compiled by nx2/native_mods.py's own commands, with this PC's compiler, into a
    shared library that exports its entry, lsn_mod_main, and nothing else (-fvisibility=hidden);
  - one mod that does not compile is left out alone: the others are built, native_mods.txt says "failed" with the compiler's
    first error line, a mod not accepted or without the permission native is "left", and a second build with nothing changed
    compiles nothing;
  - the code hash: nx2/mod_sites.py code_hash over native/ and sites.toml is host/mods.c's (manifest_code_hash, cut from the
    source and compiled over host/posix), so what the player accepts in the game is what the build takes; a package's
    (host/mods.c package_code_hash over host/mod_archive.c) is the same as its folder's, so acceptance carries over;
  - a packed native mod (.lsmod): its code extracted by the build into its work folder and built, accepted by its folder's
    hash, and its library loaded by the driver below; a package with a name the game refuses, two packages of one id, and a
    package beside a folder of its id (the folder wins) left out, each said why;
  - the loader (tests/native_mods_test.c over host/modapi/native_core.c, the real one, with a fake table for the game's
    members): native API 1.2, and LSN_HAS over a 1.0 table; a library built for a newer major version, or a newer minor, is
    refused before its entry sees the table, and one built for an older minor loads; the example's entry,
    log, frame callback, the switch that stops and resumes its callbacks; the script's calls with their values both ways
    (JSON text to LsnValue and back) and the results refused (not UTF-8, too deep, not finite); a registration after the
    entry; its time published at each frame point (frames, the most, the sites' time and calls); storage_get and
    storage_set (1.1) over a fake store: refused without the permission, their arguments checked (a scope, a key of 1 to 256
    bytes, one JSON value), a value both ways, a buffer too small and the bytes it needs, null taking the key out, the store's
    LSN_E_NEWER and LSN_E_LIMIT passed on; the guest memory calls' range checks, a range whose end wraps past 2^64 included;
    the shutdown callbacks, once;
  - Windows, when llvm-mingw is on this PC (LONGSHOT_MINGW, or ~/.cache/llvm-mingw/<release>): the loader and the driver
    compiled and linked for x86_64-w64-mingw32 (LoadLibraryExW, a UTF-8 path made wide), and the example built as a DLL by
    the build's commands, exporting lsn_mod_main alone. Nothing is run there.

    python -I -B tests/test_native_mods.py
"""
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
sys.path.insert(0, str(ROOT / "nx2"))
import mods_build  # noqa: E402  (write_lists: mods.json and its trust file, where acceptance is read)
from srccut import between  # noqa: E402
import mod_sites  # noqa: E402
import native_mods  # noqa: E402

RUN_ALL_SKIP = {"windows": "the loader's driver links with -ldl and host/posix: checked on Linux (and compiled for Windows)"}
EXAMPLE = ROOT / "assets" / "modding" / "examples" / "native-hello"
FIXTURE = ROOT / "tests" / "native_mods_fixture.c"


def exported(lib, nm="llvm-nm"):
    """The names a shared library exports (its dynamic symbol table's defined functions and data, or a DLL's export table)"""
    if lib.endswith(".dll"):
        out = subprocess.run([shutil.which("llvm-readobj") or "llvm-readobj", "--coff-exports", lib], capture_output=True,
                             text=True, check=True).stdout
        return sorted(set(re.findall(r"^\s*Name: (\S+)", out, re.M)))
    out = subprocess.run([shutil.which(nm) or "nm", "-D", "--defined-only", lib], capture_output=True, text=True,
                         check=True).stdout
    return sorted({l.split()[-1] for l in out.splitlines() if len(l.split()) >= 3 and l.split()[1] in "TtDdBbRrVvWw"})


def fixture_mod(folder, newer=False, ident="local/fixture", answer=None):
    """A mod folder whose native/ includes the fixture (with FIXTURE_NEWER: the entry of the next major; answer: an entry that
    answers that version, major << 16 | minor)"""
    (folder / "native").mkdir(parents=True, exist_ok=True)
    (folder / "native" / "main.c").write_text(("#define FIXTURE_NEWER\n" if newer else "") +
                                              ("#define FIXTURE_ANSWER %d\n" % answer if answer is not None else "") +
                                              '#include "%s"\n' % FIXTURE.as_posix(), encoding="utf-8")
    (folder / "mod.json").write_text(json.dumps({"id": ident, "name": "F", "version": "1.0.0", "api": "0.1",
                                                 "permissions": ["native"], "native": {"entry": "main.c", "std": "c17"}}),
                                     encoding="utf-8")
    return folder


def pack(folder, out, extra=None):
    """The folder as a package (a zip, its names '/'-separated, UTF-8), and extra {name: bytes} entries"""
    import zipfile
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for f in sorted(Path(folder).rglob("*")):
            rel = f.relative_to(folder).as_posix()
            if f.is_dir():
                z.writestr(rel + "/", b"")
            else:
                z.write(f, rel)
        for name, data in (extra or {}).items():
            z.writestr(zipfile.ZipInfo(name), data)
    return out


def driver(cc, tmp):
    exe = str(tmp / "native_mods_test")
    if not os.path.exists(exe):
        subprocess.run([cc["cc"], "-std=gnu11", "-O1", "-Wall", "-Werror=implicit-function-declaration",
                        "-I", str(ROOT / "host"), "-I", str(ROOT / "host" / "modapi"), str(ROOT / "tests" / "native_mods_test.c"),
                        str(ROOT / "host" / "modapi" / "native_core.c"), str(ROOT / "host" / "mod_json.c"), "-o", exe, "-ldl",
                        "-lm"], check=True)
    return exe


def mod_entry(path):
    """What native_mods.build_one takes for a mod folder: id, path, hash, native"""
    doc = json.loads((Path(path) / "mod.json").read_text(encoding="utf-8"))
    return {"id": doc["id"], "path": str(path), "hash": mod_sites.code_hash(str(path)) or "",
            "native": native_mods.read_manifest(str(path))}


class Build(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="native_mods_"))
        cls.cc = native_mods.compiler()
        cls.logs = []

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def build(self, path, name):
        state, lib, note = native_mods.build_one(mod_entry(path), self.cc, str(self.tmp / name), str(self.tmp / name / "obj"),
                                                 log=self.logs.append)
        self.assertEqual(state, "built", note)
        return lib

    def test_example_exports_its_entry_alone(self):
        lib = self.build(EXAMPLE, "hello")
        self.assertEqual(exported(lib), ["lsn_mod_main"])
        # (a mod's functions and data that are not static, as vendored code has them, stay inside its library too)
        lib = self.build(fixture_mod(self.tmp / "fx_exports"), "fx_exports")
        self.assertEqual(exported(lib), ["lsn_mod_main"])

    def fixtures(self):
        """The driver's other four libraries: the fixture, the next major's, and 1.0's and 1.3's"""
        return [self.build(fixture_mod(self.tmp / "fx"), "fx"),
                self.build(fixture_mod(self.tmp / "newer", newer=True, ident="local/newer"), "newer"),
                self.build(fixture_mod(self.tmp / "v10", ident="local/v10", answer=1 << 16), "v10"),
                self.build(fixture_mod(self.tmp / "v13", ident="local/v13", answer=1 << 16 | 3), "v13")]

    def run_driver(self, hello):
        r = subprocess.run([driver(self.cc, self.tmp), hello] + self.fixtures(), capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        bad = [l for l in r.stdout.splitlines() if not l.startswith("ok - ")]
        self.assertEqual((r.returncode, bad), (0, []), r.stderr)
        self.assertGreaterEqual(sum(l.startswith("ok - ") for l in r.stdout.splitlines()), 60)

    def test_loader(self):
        self.run_driver(self.build(EXAMPLE, "hello2"))

    def test_packed(self):
        """native-hello as a .lsmod: accepted by its folder's hash, extracted into the work folder, built, and loaded"""
        game = self.tmp / "pgame"
        mods = game / "mods"
        mods.mkdir(parents=True)
        src = self.tmp / "psrc"
        shutil.copytree(EXAMPLE, src, ignore=shutil.ignore_patterns("node_modules", "build"))
        (src / "native" / ".hello.c.swp").write_text("an editor's", encoding="utf-8")
        pack(src, mods / "local.native-hello_0.1.0.lsmod")
        # (a name the game refuses; two packages of one id; a package beside a folder of its id)
        bad = fixture_mod(self.tmp / "pbad", ident="local/pbad")
        pack(bad, mods / "pbad.lsmod", {"native/../escape.c": b"int x;"})
        for n in ("twice-a", "twice-b"):
            pack(fixture_mod(self.tmp / n, ident="local/twice"), mods / (n + ".lsmod"))
        pack(fixture_mod(self.tmp / "pshadow", ident="local/shadow"), mods / "shadow.zip")
        fixture_mod(mods / "local" / "shadow", ident="local/shadow")
        want = mod_sites.code_hash(str(EXAMPLE))
        listed = [{"id": "local/native-hello", "enabled": True, "accepted": want},
                  {"id": "local/twice", "enabled": True, "accepted": mod_sites.code_hash(str(self.tmp / "twice-a"))},
                  {"id": "local/shadow", "enabled": True, "accepted": mod_sites.code_hash(str(mods / "local" / "shadow"))}]
        mods_build.write_lists(game / "mods.json", listed)
        work = self.tmp / "pwork"
        logs = []
        rows = native_mods.build(str(game), str(game / "bin"), str(work), mods=str(game / "mods.json"), log=logs.append,
                                 cc=self.cc)
        by = {r[0]: r for r in rows}
        self.assertEqual(by["local/native-hello"][1:3], (want, "built"), "\n".join(logs))
        ext = work / "native" / "packages" / "local__native-hello"
        self.assertTrue((ext / "native" / "hello.c").is_file() and not (ext / "native" / ".hello.c.swp").exists())
        self.assertEqual(mod_sites.code_hash(str(ext)), want, "the extracted code's hash is the folder's")
        self.assertEqual(by["local/twice"][2], "left")
        self.assertIn("two packages of this id", by["local/twice"][4])
        self.assertEqual(by["local/shadow"][1], mod_sites.code_hash(str(mods / "local" / "shadow")),
                         "the folder of the id is the mod, not its package")
        self.assertNotIn("local/pbad", by)
        self.assertTrue(any("pbad.lsmod: left out" in l and "refuses" in l for l in logs), "\n".join(logs))
        self.run_driver(str(game / by["local/native-hello"][3]))
        # (nothing changed: extracted again, compiled nothing)
        again = native_mods.build(str(game), str(game / "bin"), str(work), mods=str(game / "mods.json"), log=logs.append,
                                  cc=self.cc)
        self.assertEqual({r[0]: r[4] for r in again}["local/native-hello"], "built before from the same code")
        # (the code changed in the package: not accepted any more)
        (src / "native" / "hello.c").write_text((src / "native" / "hello.c").read_text(encoding="utf-8") + "\n",
                                                encoding="utf-8")
        pack(src, mods / "local.native-hello_0.1.0.lsmod")
        rows = native_mods.build(str(game), str(game / "bin"), str(work), mods=str(game / "mods.json"), log=logs.append,
                                 cc=self.cc)
        self.assertEqual({r[0]: r[2] for r in rows}["local/native-hello"], "left")

    def test_one_failure_leaves_out_that_mod_alone(self):
        game = self.tmp / "game"
        mods = game / "mods"
        shutil.copytree(EXAMPLE, mods / "native-hello")
        bad = fixture_mod(mods / "broken", ident="local/broken")
        (bad / "native" / "main.c").write_text('#include "longshot_native.h"\nLSN_MOD_MAIN(a, s) { return undeclared; }\n',
                                               encoding="utf-8")
        fixture_mod(mods / "asks", ident="local/asks")   # (not accepted)
        noperm = fixture_mod(mods / "noperm", ident="local/noperm")
        doc = json.loads((noperm / "mod.json").read_text(encoding="utf-8"))
        doc["permissions"] = []
        (noperm / "mod.json").write_text(json.dumps(doc), encoding="utf-8")
        listed = [{"id": "local/broken", "enabled": True, "accepted": mod_sites.code_hash(str(bad))},
                  {"id": "local/native-hello", "enabled": True, "accepted": mod_sites.code_hash(str(mods / "native-hello"))},
                  {"id": "local/asks", "enabled": True},
                  {"id": "local/noperm", "enabled": True, "accepted": mod_sites.code_hash(str(noperm))}]
        mods_build.write_lists(game / "mods.json", listed)
        work = self.tmp / "work"
        rows = native_mods.build(str(game), str(game / "bin"), str(work), mods=str(game / "mods.json"),
                                 log=self.logs.append, cc=self.cc)
        by = {r[0]: r for r in rows}
        self.assertEqual([r[0] for r in rows], ["local/broken", "local/native-hello", "local/asks", "local/noperm"])
        self.assertEqual(by["local/broken"][2], "failed")
        self.assertIn("main.c", by["local/broken"][4])
        self.assertRegex(by["local/broken"][4], r"error: use of undeclared identifier 'undeclared'")
        self.assertEqual(by["local/native-hello"][2], "built")
        self.assertEqual(by["local/native-hello"][3], "bin/mods_native/local__native-hello" + (".dll" if os.name == "nt" else ".so"))
        self.assertTrue((game / by["local/native-hello"][3]).is_file())
        self.assertEqual(by["local/asks"][2:4], ("left", None))
        self.assertIn("not accepted", by["local/asks"][4])
        self.assertIn("permission native", by["local/noperm"][4])
        lines = (game / native_mods.LIST_NAME).read_text(encoding="utf-8").splitlines()
        self.assertTrue(lines[0].startswith("# native_mods.txt 1:"))
        self.assertEqual([l.split("\t")[:3] for l in lines[1:]], [[r[0], r[1] or "-", r[2]] for r in rows])
        self.assertTrue(all(l.count("\t") == 4 for l in lines[1:]))
        # (nothing changed: nothing compiled again)
        again = native_mods.build(str(game), str(game / "bin"), str(work), mods=str(game / "mods.json"),
                                  log=self.logs.append, cc=self.cc)
        self.assertEqual({r[0]: r[4] for r in again}["local/native-hello"], "built before from the same code")

    def test_code_hash_is_the_games(self):
        """host/mods.c manifest_code_hash, cut from the source and compiled over host/posix, against mod_sites.code_hash"""
        mods_c = (ROOT / "host" / "mods.c").read_text(encoding="utf-8")
        cut = between(mods_c, "#define NATIVE_DEPTH 8", "/* The hash of a mod's code, as mods-trust.json")
        src = self.tmp / "hash.c"
        src.write_text('''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "mod_archive.h"
typedef struct { char path[MAX_PATH]; int native, sites, package; char code[80]; } Mod;
#define CODE_FILE_MAX (64ll << 20)
static int name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int listable(const char *name) { return !strpbrk(name, "\\t\\r\\n"); }
''' + cut + '''
int main(int argc, char **argv) {
    Mod m;
    memset(&m, 0, sizeof m);
    snprintf(m.path, sizeof m.path, "%s", argv[1]);
    m.native = atoi(argv[2]), m.sites = atoi(argv[3]);
    if (m.sites < 0) package_code_hash(&m);   /* (argv[1] a package) */
    else manifest_code_hash(&m);
    puts(m.code);
    return 0;
}
''', encoding="utf-8")
        exe = str(self.tmp / "hash")
        posix = self.tmp / "win32_posix.o"
        subprocess.run([self.cc["cc"], "-c", "-std=gnu11", "-O1", "-w", "-D_GNU_SOURCE", "-I", str(ROOT / "host" / "posix"),
                        "-I", str(ROOT / "host"), str(ROOT / "host" / "posix" / "win32_posix.c"), "-o", str(posix)], check=True)
        # (the package's reader, as tests/test_modrt.py builds it: host/mod_archive.c over miniz, without host/posix)
        archive = []
        miniz = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO",
                 "-DMINIZ_NO_TIME"]
        for name in ("host/mod_archive.c", "third_party/miniz/miniz.c"):
            obj = self.tmp / (Path(name).stem + ".o")
            subprocess.run([self.cc["cc"], "-c", "-std=gnu11", "-O1", "-w", "-D_GNU_SOURCE", "-I", str(ROOT / "host"), "-I",
                            str(ROOT / "third_party" / "miniz")] + miniz + [str(ROOT / name), "-o", str(obj)], check=True)
            archive.append(str(obj))
        subprocess.run([self.cc["cc"], "-std=gnu11", "-O1", "-w", "-D_GNU_SOURCE", "-I", str(ROOT / "host" / "posix"),
                        "-I", str(ROOT / "host"), str(src), str(posix)] + archive + ["-o", exe, "-lpthread", "-ldl", "-lm"],
                       check=True)
        mod = self.tmp / "hashed"
        shutil.copytree(EXAMPLE, mod)
        (mod / "native" / "sub").mkdir()
        (mod / "native" / "sub" / "util.h").write_text("#define UTIL 1\n", encoding="utf-8")
        (mod / "native" / ".hello.c.swp").write_text("an editor's", encoding="utf-8")
        (mod / "sites.toml").write_text("format = 1\n", encoding="utf-8")

        def game(native, sites, path=None):
            return subprocess.run([exe, str(path or mod), str(native), str(sites)], capture_output=True, text=True,
                                  check=True).stdout.strip()

        want = mod_sites.code_hash(str(mod))
        self.assertTrue(want.startswith("sha256:"))
        self.assertEqual(game(1, 1), want)
        self.assertEqual(mod_sites.code_files(str(mod)), ["native/hello.c", "native/sub/util.h", "sites.toml"])
        (mod / "native" / ".hello.c.swp").write_text("changed", encoding="utf-8")
        self.assertEqual(mod_sites.code_hash(str(mod)), want, "a dot file is not the mod's code")
        (mod / "native" / "sub" / "util.h").write_text("#define UTIL 2\n", encoding="utf-8")
        self.assertNotEqual(mod_sites.code_hash(str(mod)), want, "a header is the mod's code")
        self.assertEqual(game(1, 1), mod_sites.code_hash(str(mod)))
        # (packed: the archive's entries hash as the folder's files; its editor's file and a file outside native/ are not code.
        #  The extra file has a name of its own: two entries of one name are a package the game refuses whole)
        pkg = pack(mod, self.tmp / "hashed.lsmod", {"NOTES.txt": b"not code", "native/sub/.x/inside.c": b"hidden"})
        self.assertEqual(game(1, -1, pkg), mod_sites.code_hash(str(mod)), "a package's code hash is its folder's")
        ext = native_mods.extract(str(pkg), str(self.tmp / "hashed_ext"))
        self.assertEqual(mod_sites.code_hash(ext), mod_sites.code_hash(str(mod)), "and the build's extracted copy's")
        deep = pack(mod, self.tmp / "deep.lsmod", {"native/" + "d/" * 8 + "x.c": b"x"})
        self.assertEqual(game(1, -1, deep), "unreadable", "folders deeper than NATIVE_DEPTH: no hash, as for a folder")
        (mod / "sites.toml").unlink()
        shutil.rmtree(mod / "native")
        (mod / "sites.toml").write_text("format = 1\n", encoding="utf-8")
        self.assertEqual(game(0, 1), mod_sites.code_hash(str(mod)), "a mod with sites.toml alone: the hash as before")


def mingw_root():
    found = os.environ.get("LONGSHOT_MINGW") or next(iter(sorted(glob.glob(os.path.expanduser(
        "~/.cache/llvm-mingw/llvm-mingw-*-x86_64")), reverse=True)), "")
    return found if found and os.path.isfile(os.path.join(found, "bin", "clang")) else ""


@unittest.skipUnless(mingw_root(), "no llvm-mingw on this PC (LONGSHOT_MINGW or ~/.cache/llvm-mingw): Windows not compiled")
class Windows(unittest.TestCase):
    def test_compiles_for_windows(self):
        root = mingw_root()
        tmp = Path(tempfile.mkdtemp(prefix="native_win_"))
        try:
            cc = {"cc": os.path.join(root, "bin", "clang"), "cxx": os.path.join(root, "bin", "clang++"),
                  "target": ["--target=x86_64-w64-mingw32", "-fms-extensions", "-D_CRT_SECURE_NO_WARNINGS"],
                  "cpu": ["-march=x86-64-v2", "-ffp-contract=off"], "windows": True, "mingw": True}
            m = mod_entry(EXAMPLE)
            m["id"] = "local/native-hello"
            old = os.environ.get("RX_TARGET")
            os.environ["RX_TARGET"] = "windows"   # (lib_name: a .dll)
            try:
                state, lib, note = native_mods.build_one(m, cc, str(tmp / "out"), str(tmp / "obj"), log=lambda *_: None)
            finally:
                os.environ.pop("RX_TARGET") if old is None else os.environ.__setitem__("RX_TARGET", old)
            self.assertEqual((state, os.path.basename(lib)), ("built", "local__native-hello.dll"), note)
            self.assertEqual(exported(lib), ["lsn_mod_main"])
            fx = fixture_mod(tmp / "fx")
            os.environ["RX_TARGET"] = "windows"
            try:
                state, lib, note = native_mods.build_one(mod_entry(fx), cc, str(tmp / "out"), str(tmp / "obj_fx"),
                                                         log=lambda *_: None)
            finally:
                os.environ.pop("RX_TARGET") if old is None else os.environ.__setitem__("RX_TARGET", old)
            self.assertEqual((state, exported(lib)), ("built", ["lsn_mod_main"]), note)
            exe = str(tmp / "native_mods_test.exe")
            subprocess.run([cc["cc"]] + cc["target"] + ["-std=gnu11", "-O1", "-Wall", "-Werror=implicit-function-declaration",
                            "-I", str(ROOT / "host"), "-I", str(ROOT / "host" / "modapi"),
                            str(ROOT / "tests" / "native_mods_test.c"), str(ROOT / "host" / "modapi" / "native_core.c"),
                            str(ROOT / "host" / "mod_json.c"), "-fuse-ld=lld", "-static", "-o", exe], check=True)
            self.assertTrue(os.path.isfile(exe))
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    unittest.main(verbosity=2)
