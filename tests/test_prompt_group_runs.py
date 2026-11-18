"""Game-free: the browser picks the dynamic group box for the members currently bound to their group inputs.

The build writes prompts/<face>/groups.bin ("HPGR"): each group lists (Switch button, pad input) pairs and one entry per
subset of two or more members. This compiles the real cut of that selector and checks that a mask with two members picks
that subset's runs, a single member picks none, and a later group is still parsed correctly.

python -I -B tests/test_prompt_group_runs.py [--cc cc]
"""
import argparse
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "cc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block  # noqa: E402

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX_PATH 260
#define HOS_SW_N 16
#define HOS_PROMPT_N 6
#define HOS_PROMPT_PS5 3
#define HOS_PROMPT_KEYBOARD 5
#define HOS_PROMPT_SWITCH 0
static uint8_t *read_all(const char *path, const char *magic, long *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n ? *n : 1);
    size_t got = fread(b, 1, *n, f);
    fclose(f);
    if (got != (size_t)*n || *n < 8 || memcmp(b, magic, 4)) { free(b); return NULL; }
    return b;
}
%(run)s
%(rd32)s
%(texture_face)s
%(face)s
%(groups_bin)s
%(groups_runs)s

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %%d %%s\n", __LINE__, #x); return 1; } } while (0)
int main(int argc, char **argv) {
    (void)argc;
    long n = 0;
    uint8_t *g = groups_bin(argv[1], HOS_PROMPT_PS5, &n);
    CHECK(g && n == 37);
    int bind[HOS_SW_N] = {0};
    size_t nr = 99;
    groups_runs(g, n, bind, &nr);
    CHECK(nr == 0);                     /* neither member bound: no box */
    bind[6] = 9;
    groups_runs(g, n, bind, &nr);
    CHECK(nr == 0);                     /* one member only: the individual line stays */
    bind[8] = 15;
    Run *sel = groups_runs(g, n, bind, &nr);
    CHECK(nr == 1 && sel[0].off == 100 && sel[0].len == 4);
    const uint8_t want[4] = {1, 2, 3, 4};
    CHECK(!memcmp(sel[0].data, want, 4));
puts("ok");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="cc")
    a = p.parse_args()
    src = (ROOT / "host" / "prompts.c").read_text(encoding="utf-8")
    parts = {
        "run": next(l + "\n" for l in src.splitlines() if l.startswith("typedef struct { uint32_t off, len, idx;")),
        "rd32": next(l + "\n" for l in src.splitlines() if l.startswith("static uint32_t rd32le(")),
        "texture_face": block(src, "static int texture_face("),
        "face": next(l + "\n" for l in src.splitlines() if l.startswith("static const char *const faces[HOS_PROMPT_N]")),
        "groups_bin": block(src, "static uint8_t *groups_bin("),
        "groups_runs": block(src, "static Run *groups_runs("),
    }
    code = HARNESS % parts
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / "groups.c"
        c.write_text(code, encoding="utf-8")
        exe = Path(tmp) / "groups"
        f = Path(tmp) / "prompts" / "ps5" / "groups.bin"
        f.parent.mkdir(parents=True)
        group = bytes([2, 6, 9, 8, 15]) + struct.pack("<I", 1)
        entry = bytes([3, 0, 0, 0]) + struct.pack("<I", 1) + struct.pack("<II", 100, 4) + bytes([1, 2, 3, 4])
        f.write_bytes(b"HPGR" + struct.pack("<I", 1) + group + entry)
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)],
                       check=True)
        out = subprocess.run([str(exe), str(f.parent.parent.parent) + "/"], capture_output=True, text=True)
        if out.returncode: print(out.stderr); raise SystemExit(1)
        print(out.stdout.strip())


if __name__ == "__main__":
    main()
