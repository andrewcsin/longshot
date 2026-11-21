"""Game-free: host/bfres_edit.c reads a model's relocation table within its limits. A mod's skin renames textures in the
model a mod ships (host/mod_assets.c, through bfres_rename_textures), so the table is a mod's data. On a BFRES made here
(tests/test_mod_assets.py's Fres: no game data), checks:

- a table whose entries name more pointers than the file has room for (two entries of 65535 structures of 255 pointers,
  33 million in all: past the reader's 2^24 cap) is refused with a reason, and the harness ends normally: built with
  AddressSanitizer where the compiler links it, so a block freed twice (the cap was checked after realloc, and the old
  block freed) stops it;
- an entry whose last pointer is past the file's end is refused;
- the same model with its table as made is renamed.

    python -I -B tests/test_bfres_relocations.py [--cc gcc]
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mod_assets as assets  # noqa: E402  (its BFRES made here: Fres)

WINDOWS = os.name == "nt"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bfres_edit.h"
int main(int argc, char **argv) {   /* <bfres>: rename Mt_Body_Alb to X; "ok <bytes>" or "refused <why>" */
    if (argc != 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 3;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) return 4;
    fclose(f);
    const char *from[] = {"Mt_Body_Alb"}, *to[] = {"X"};
    uint8_t *out = NULL;
    size_t out_n = 0;
    char why[256] = "";
    if (bfres_rename_textures(b, (size_t)n, from, to, 1, NULL, &out, &out_n, why, sizeof why)) printf("ok %zu\n", out_n);
    else printf("refused %s\n", why);
    free(out), free(b);
    return 0;
}
"""


def check(cond, what):
    if not cond:
        raise SystemExit("test_bfres_relocations: FAIL: " + what)


def with_entries(f, extra):
    """f's bytes with extra relocation entries (at, structs, offs, pad) after section 0's own"""
    b = bytearray(f.b)
    rlt = f.rlt
    s0, s1 = rlt + 0x10, rlt + 0x28
    ei, ec = struct.unpack_from("<II", b, s0 + 0x10)
    at = rlt + 0x10 + 0x18 * 2 + 8 * (ei + ec)   # (section 0's entries are last in the file: section 1 has none)
    new = b"".join(struct.pack("<IHBB", *e) for e in extra)
    b[at:at] = new
    struct.pack_into("<I", b, s0 + 0x14, ec + len(extra))
    struct.pack_into("<I", b, s1 + 0x10, ei + ec + len(extra))
    struct.pack_into("<I", b, 0x1c, len(b))
    return bytes(b)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="bfres-rlt-") as t:
        tmp = Path(t)
        (tmp / "h.c").write_text(HARNESS, encoding="utf-8")
        exe = tmp / ("h.exe" if WINDOWS else "h")
        base = [a.cc, "-std=gnu11", "-g", "-O1", "-Wall", "-I", str(ROOT / "host"), str(tmp / "h.c"), str(ROOT / "host/bfres_edit.c"),
                "-o", str(exe)]
        asan = not WINDOWS and subprocess.run(base[:1] + ["-fsanitize=address"] + base[1:], capture_output=True).returncode == 0
        if not asan:
            subprocess.run(base, check=True)
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:allocator_may_return_null=1:exitcode=86")

        def run(data, name):
            (tmp / name).write_bytes(data)
            r = subprocess.run([str(exe), str(tmp / name)], capture_output=True, text=True, timeout=300, env=env)
            check(r.returncode == 0, "%s: the harness stopped (%d)%s: %s" % (name, r.returncode, " (AddressSanitizer)" if asan
                                                                              else "", r.stderr[-1500:]))
            return r.stdout.strip()

        f = assets.Fres([("Mt_Body", ["Mt_Body_Alb", "Mt_Body_Nrm"])], ["Root", "Head"], 64)
        got = run(bytes(f.b), "good.bfres")
        check(got.startswith("ok"), "the model as made is renamed: %s" % got)
        got = run(with_entries(f, [(0x40, 65535, 255, 0), (0x40, 65535, 255, 0)]), "many.bfres")
        check(got.startswith("refused") and "memory" not in got, "33 million relocated pointers: refused, not out of memory: %s" % got)
        got = run(with_entries(f, [(len(f.b), 1, 3, 0)]), "past.bfres")
        check(got.startswith("refused"), "a pointer past the file's end: refused: %s" % got)
    print("PASS: BFRES relocations: a table of more pointers than the file holds and one past its end refused%s; the model as "
          "made renamed" % (" (AddressSanitizer)" if asan else ""))


if __name__ == "__main__":
    main()
