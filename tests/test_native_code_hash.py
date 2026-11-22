"""Game-free: the hash of a manifest mod's own code (its native/ folder and its sites.toml, mods-trust.json's "accepted") is the same
from the game's two makers of it, host/mods.c manifest_code_hash (what the game accepts) and nx2/mod_sites.py code_hash
(what the build compares, and nx2/native_mods.py builds by), over the shared vector tests/mod_vectors/native_code_hash.json
(the launcher's copy is tests/fixtures/mod_vectors/native_code_hash.json, which its Core/ModsCode.cs ManifestHash passes:
keep the two the same, byte for byte) and over the cases where the two once differed, which the vector leaves to the
launcher's own checks: a native/ folder with no file ("unreadable"), and a name in it that is not UTF-8 text or holds a
tab, carriage return or line feed ("unnamed", no file read, before every other reason).

The C is cut from host/mods.c (listable, native_files, manifest_code_hash) and compiled over host/posix with the real
host/mods_list.c (mods_list_utf8) and host/mod_archive.c (package_code_hash's reader, tests/mods_build.py archive); its
main sets the mod's sites and native as host/mods.c's index does.

    python -I -B tests/test_native_code_hash.py
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
sys.path.insert(0, str(ROOT / "nx2"))
from srccut import between  # noqa: E402
import mod_sites  # noqa: E402
import native_mods  # noqa: E402
import mods_build  # noqa: E402  (host/mod_archive.c and miniz, which package_code_hash in the cut reads a package with)

RUN_ALL_SKIP = {"windows": "host/mods.c's hash is compiled over host/posix: checked on Linux"}
VECTOR = ROOT / "tests" / "mod_vectors" / "native_code_hash.json"

HARNESS = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <windows.h>
#include "mods_list.h"
#include "mod_archive.h"
typedef struct { char path[MAX_PATH]; int native, sites; char code[80]; } Mod;
#define CODE_FILE_MAX (64ll << 20)
static int name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
%s
%s
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    Mod m;
    memset(&m, 0, sizeof m);
    snprintf(m.path, sizeof m.path, "%%s", argv[1]);
    char probe[MAX_PATH];
    struct stat st;
    /* (host/mods.c's index of a manifest mod: sites is a file sites.toml, native a folder native) */
    snprintf(probe, sizeof probe, "%%s/sites.toml", argv[1]);
    m.sites = stat(probe, &st) == 0 && !S_ISDIR(st.st_mode);
    snprintf(probe, sizeof probe, "%%s/native", argv[1]);
    m.native = stat(probe, &st) == 0 && S_ISDIR(st.st_mode);
    if (m.sites || m.native) manifest_code_hash(&m);   /* (code_hash: else "", no code) */
    puts(m.code);
    return 0;
}
'''


class NativeCodeHash(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="native_code_hash_"))
        mods_c = (ROOT / "host" / "mods.c").read_text(encoding="utf-8")
        # (the index and code_hash as the harness's main has them)
        assert "m->native = dir_exists(probe);" in mods_c and "if (m->sites || m->native) {" in mods_c, \
            "host/mods.c no longer finds a manifest mod's code as this check's main does"
        listable = between(mods_c, "static int listable(const char *name)", "static int code_hashed(")
        cut = between(mods_c, "#define NATIVE_DEPTH 8", "/* The hash of a mod's code, as mods-trust.json")
        src = cls.tmp / "hash.c"
        src.write_text(HARNESS % (listable, cut), encoding="utf-8")
        cc = native_mods.compiler()["cc"]
        flags = ["-std=gnu11", "-O1", "-w", "-D_GNU_SOURCE", "-I", str(ROOT / "host" / "posix"), "-I", str(ROOT / "host")]
        posix = cls.tmp / "win32_posix.o"
        subprocess.run([cc, "-c"] + flags + [str(ROOT / "host" / "posix" / "win32_posix.c"), "-o", str(posix)], check=True)
        cls.exe = str(cls.tmp / "hash")
        archive = mods_build.archive(ROOT / "host", cls.tmp)
        subprocess.run([cc] + flags + [str(src), str(ROOT / "host" / "mods_list.c"), str(posix), *archive, "-o", cls.exe,
                                       "-lpthread", "-ldl", "-lm"], check=True)
        cls.n = 0

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def mod(self, manifest, files):
        """A mod folder of files {name: text, or bytes}; a name may be bytes (not UTF-8)"""
        type(self).n += 1
        d = self.tmp / ("m%d" % self.n)
        d.mkdir()
        (d / "mod.json").write_bytes(manifest.encode("utf-8"))
        for name, body in files.items():
            path = os.path.join(os.fsencode(str(d)), name if isinstance(name, bytes) else name.encode("utf-8"))
            if body is None:   # (an empty folder)
                os.makedirs(path, exist_ok=True)
                continue
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(body if isinstance(body, bytes) else body.encode("utf-8"))
        return d

    def both(self, d):
        """(the game's, the build's): host/mods.c's code ("" for no code) and mod_sites.code_hash's (None for no code)"""
        c = subprocess.run([self.exe, str(d)], capture_output=True, text=True, check=True).stdout.strip()
        return c or None, mod_sites.code_hash(str(d))

    def test_the_shared_vector(self):
        doc = json.loads(VECTOR.read_text(encoding="utf-8"))
        self.assertTrue(doc["cases"])
        for case in doc["cases"]:
            files = {n: bytes.fromhex(t) if n.endswith("bin.c") else t for n, t in case["files"].items()}
            with self.subTest(case["name"]):
                self.assertEqual(self.both(self.mod(doc["manifest"], files)), (case["hash"], case["hash"]))

    def test_an_empty_native_folder_is_unreadable(self):
        man = json.loads(VECTOR.read_text(encoding="utf-8"))["manifest"]
        self.assertEqual(self.both(self.mod(man, {"native": None})), ("unreadable", "unreadable"))
        self.assertEqual(self.both(self.mod(man, {"native/sub/deeper": None})), ("unreadable", "unreadable"))
        self.assertEqual(self.both(self.mod(man, {"native/.main.c.swp": "x"})), ("unreadable", "unreadable"),
                         "a folder of an editor's files alone")
        # (with sites.toml beside it: that file is the code, as with no native/ folder)
        alone = self.mod(man, {"sites.toml": "s"})
        game, build = self.both(self.mod(man, {"native": None, "sites.toml": "s"}))
        self.assertTrue(game.startswith("sha256:"))
        self.assertEqual((game, build), self.both(alone))
        self.assertEqual(native_mods.sources(str(self.mod(man, {"native": None}))), [])

    def test_a_name_that_is_not_listable_is_unnamed(self):
        man = json.loads(VECTOR.read_text(encoding="utf-8"))["manifest"]
        for name in ("native/a\tb.c", "native/a\nb.c", "native/a\rb.c", b"native/caf\xe9.c", b"native/\xed\xa0\x80.c",
                     "native/t\tab/x.c", b"native/\xff/x.c"):
            with self.subTest(name):
                d = self.mod(man, {name: "x", "native/main.c": "m", "sites.toml": "s"})
                self.assertEqual(self.both(d), ("unnamed", "unnamed"))
                self.assertIsNone(mod_sites.code_files(str(d)))
        # (before every other reason: an unreadable file, too deep a folder)
        d = self.mod(man, {"native/a\tb.c": "x", "native/1/2/3/4/5/6/7/8/x.c": "too deep"})
        self.assertEqual(self.both(d), ("unnamed", "unnamed"))
        # (a name with a leading '.' is not looked at)
        d = self.mod(man, {"native/.a\tb.swp": "x", "native/main.c": "m"})
        game, build = self.both(d)
        self.assertTrue(game.startswith("sha256:"))
        self.assertEqual(game, build)

    def test_native_mods_leaves_an_unnamed_mod_with_its_reason(self):
        text = (ROOT / "nx2" / "native_mods.py").read_text(encoding="utf-8")
        self.assertIn('elif h == "unnamed":', text, "nx2/native_mods.py collect says why an unnamed mod is not built")


if __name__ == "__main__":
    unittest.main()
