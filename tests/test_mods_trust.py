"""mods-trust.json (host/mods_trust.c; docs/dev/reference/mods.md#the-trust-file), game-free: where it is beside a list, in
the game and in the build (nx2/exefs_patches.py trust_file) alike, the game folder's own for a list in the game folder's
user/ folder (which the sandbox lets the game write); the values it takes (a SHA-256 "accepted", a "granted" of the unsafe
tier alone, each once); an edit that keeps the rest of the file and writes no switch; the "granted" the loader is told (the
unsafe tier's from the trust file alone, the rest from mods.json); the broker's request (three strings, nothing after, and
only a grant taken back: never code accepted or an unsafe grant, which a confined game taken over could send); and
that the unsafe tier it keeps is modapi/schema/api.toml's (risk "unsafe", not system-only).

    python -I tests/test_mods_trust.py [--cc gcc]
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import exefs_patches as ep  # noqa: E402

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mods_trust.h"
int main(int argc, char **argv) {
    const char *cmd = argv[1];
    char out[4096];
    if (!strcmp(cmd, "path") && argc == 4) {
        if (mods_trust_path(argv[2], *argv[3] ? argv[3] : NULL, out, sizeof out)) printf("%s\n", out);
        else printf("none\n");
    } else if (!strcmp(cmd, "ok") && argc == 4) {
        printf("%d\n", mods_trust_value_ok(argv[2], argv[3]));
    } else if (!strcmp(cmd, "edit") && argc == 6) {
        size_t n = 0;
        const char *why = "";
        char *t = mods_trust_edit(argv[2], strlen(argv[2]), argv[3], argv[4], argv[5], &n, &why);
        if (t) printf("%s", t);
        else printf("refused %s\n", why);
        free(t);
    } else if (!strcmp(cmd, "granted") && argc == 4) {
        char *g = mods_trust_granted(*argv[2] ? argv[2] : NULL, *argv[3] ? argv[3] : NULL);
        printf("%s\n", g ? g : "null");
        free(g);
    } else if (!strcmp(cmd, "record") && argc == 3) {
        char why[300];
        static const char good[] = "a/b\0accepted\0sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        const int r1 = mods_trust_record(argv[2], good, sizeof good, why, sizeof why);
        const int r2 = mods_trust_record(argv[2], good, sizeof good - 1, why, sizeof why);   /* (no 0 after the value) */
        const int r3 = mods_trust_record(argv[2], "a/b\0accepted\0x\0more", 19, why, sizeof why);
        const int r4 = mods_trust_record(argv[2], "\0accepted\0x", 12, why, sizeof why);
        printf("%d %d %d %d\n", r1, r2, r3, r4);
    } else if (!strcmp(cmd, "rec") && argc == 6) {   /* (one request: the file at argv[2], id, key, value) */
        char why[300], req[2048];
        const size_t n = mods_trust_request(req, sizeof req, argv[3], argv[4], argv[5]);
        const int r = mods_trust_record(argv[2], req, n, why, sizeof why);
        printf("%d %s\n", r, why);
    } else if (!strcmp(cmd, "unsafe")) {
        for (int i = 0; mods_trust_unsafe_names[i]; i++) printf("%s\n", mods_trust_unsafe_names[i]);
    } else {
        return 2;
    }
    return 0;
}
'''

HASH = "sha256:" + "0123456789abcdef" * 4


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    args = ap.parse_args()
    failures = []

    def check(what, got, want):
        if got != want:
            failures.append("%s: got %r, want %r" % (what, got, want))

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "driver.c").write_text(DRIVER, encoding="utf-8")
        exe = tmp / ("driver" + (".exe" if os.name == "nt" else ""))
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(tmp / "driver.c"),
                        str(ROOT / "host/mods_trust.c"), str(ROOT / "host/mods_list.c"), str(ROOT / "host/mod_json.c"),
                        "-o", str(exe)], check=True)

        def run(*a):
            return subprocess.run([str(exe), *a], capture_output=True, text=True, check=True).stdout

        # where it is: beside the list, the game folder's own for a list in its user/ folder; the build's rule the same
        game = str(tmp / "game")
        for listed, want in ((str(tmp / "u" / "mods.json"), str(tmp / "u" / "mods-trust.json")),
                             (str(tmp / "inst" / "one.json"), str(tmp / "inst" / "one-trust.json")),
                             (str(tmp / "inst" / "list"), str(tmp / "inst" / "list-trust.json")),
                             (os.path.join(game, "mods.json"), os.path.join(game, "mods-trust.json")),
                             (os.path.join(game, "user", "mods.json"), os.path.join(game, "mods-trust.json")),
                             (os.path.join(game + "2", "user", "mods.json"), os.path.join(game + "2", "user", "mods-trust.json")),
                             (os.path.join(game, "x", "user", "mods.json"), os.path.join(game, "x", "user", "mods-trust.json"))):
            check("path %s" % listed, run("path", listed, game + os.sep).strip(), want)
            check("the build's path %s" % listed, ep.trust_file(listed, game), want)
        check("path with no game folder", run("path", os.path.join(game, "user", "mods.json"), "").strip(),
              os.path.join(game, "user", "mods-trust.json"))

        # the values it takes
        for key, value, want in (("accepted", HASH, "1"), ("accepted", HASH.upper(), "0"), ("accepted", HASH[:-1], "0"),
                                 ("accepted", "fnv1a64:0000000000000000", "0"), ("granted", "[]", "1"),
                                 ("granted", '["native", "memory.write"]', "1"), ("granted", '["native", "native"]', "0"),
                                 ("granted", '["storage"]', "0"), ("granted", '["net:*"]', "0"), ("granted", '"native"', "0"),
                                 ("granted", "[1]", "0"), ("enabled", "true", "0")):
            check("value %s %s" % (key, value), run("ok", key, value).strip(), want)

        # an edit: the rest of the file kept, no switch written, a key that is not the file's refused
        before = json.dumps({"mods": [{"id": "a/one", "accepted": HASH, "note": "kept"}, {"id": "a/two", "enabled": False}],
                             "cheats": {"x": True}, "other": 1})
        after = json.loads(run("edit", before, "a/two", "granted", '["hooks.unsafe"]'))
        check("edit", after, {"mods": [{"id": "a/one", "accepted": HASH, "note": "kept"},
                                       {"id": "a/two", "granted": ["hooks.unsafe"]}], "other": 1})
        check("edit: a new entry", json.loads(run("edit", "", "b/new", "accepted", HASH)), {"mods": [{"id": "b/new", "accepted": HASH}]})
        check("edit: a value it does not take", run("edit", before, "a/two", "granted", '["storage"]').split(" ")[0], "refused")
        check("edit: not a list", run("edit", "[]", "a/two", "accepted", HASH).split(" ")[0], "refused")
        check("edit: not an id", run("edit", before, "", "accepted", HASH).split(" ")[0], "refused")

        # what the loader is told: mods.json's grants but the unsafe tier's, then the trust file's of that tier
        for listed, trusted, want in (('["storage", "native", "net:wss://a.example"]', '["memory.write", "storage"]',
                                       '["storage","net:wss://a.example","memory.write"]'),
                                      ("", '["native"]', '["native"]'), ('["native"]', "", "[]"), ("", "", "null"),
                                      ('["a\\"b", "storage", "storage"]', "", '["storage"]')):
            check("granted %s + %s" % (listed, trusted), run("granted", listed, trusted).strip(), want)

        # the broker's request: three strings, each ended, nothing after; and only ever a narrowing of what the file holds. The
        # broker's client is the confined game, which may have been taken over: it may take a grant back, never accept code
        # or grant the unsafe tier (audit N7), which the launcher or a game that is not confined writes itself
        trust = tmp / "rec-trust.json"
        check("record", run("record", str(trust)).strip(), "1 1 1 1")
        check("record: code accepted by the confined game, nothing written", trust.exists(), False)
        HASH2 = "sha256:" + "f" * 64
        trust.write_text(json.dumps({"mods": [{"id": "a/b", "accepted": HASH, "granted": ["native", "memory.write"]}]}),
                         encoding="utf-8")
        for key, value, want in (("accepted", HASH, "0"), ("accepted", HASH2, "1"),
                                 ("granted", '["native","memory.write","hooks.unsafe"]', "1"),
                                 ("granted", '["memory.write"]', "0"), ("granted", '["native"]', "1"), ("granted", "[]", "0")):
            check("record %s %s" % (key, value), run("rec", str(trust), "a/b", key, value).split(" ")[0], want)
        check("record: a grant taken back kept, nothing widened", json.loads(trust.read_text(encoding="utf-8")),
              {"mods": [{"id": "a/b", "accepted": HASH, "granted": []}]})
        for ident, key, value, want in (("c/new", "accepted", HASH, "1"), ("c/new", "granted", '["native"]', "1"),
                                        ("c/new", "granted", "[]", "0")):
            check("record for an id the file has not %s %s" % (key, value), run("rec", str(trust), ident, key, value).split(" ")[0], want)

        # the unsafe tier it keeps is the schema's
        schema = tomllib.loads((ROOT / "modapi/schema/api.toml").read_text(encoding="utf-8"))
        unsafe = [p["name"] for p in schema["permission"] if p.get("risk") == "unsafe" and not p.get("system")]
        check("the unsafe tier", run("unsafe").split(), unsafe)

    for f in failures:
        print("FAIL: " + f)
    if failures:
        raise SystemExit(1)
    print("PASS: mods-trust.json: where it is (in the game and the build), what it takes, an edit, the grants the loader is "
          "told, the broker's request, the schema's unsafe tier")


if __name__ == "__main__":
    main()
