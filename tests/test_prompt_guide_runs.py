"""Game-free: the System page's guide runs are picked by each control's binding and written in the right order.

Issue 1211: guide.bin has one line per slot and pad input. host/prompts.c must select the line of the bound input, append it
to the texture runs, and give the appended runs later write indices (each file's add_run numbers from 0, so without this the
base guide textures would be written over the lines). This compiles the real cut of the selector and checks both.

python -I -B tests/test_prompt_guide_runs.py [--cc gcc]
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

HARNESS_READALL = r'''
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
'''

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX_PATH 260
#define HOS_PROMPT_N 6
#define HOS_PROMPT_PS5 3
#define HOS_PROMPT_KEYBOARD 5
#define HOS_PROMPT_SWITCH 0
#define HOS_SW_N 16
%(readall)s
%(run)s
%(order)s
%(add)s
%(rd32)s
%(texruns)s
%(face)s
%(texture_face)s
%(guide)s
%(append)s

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %%d %%s\n", __LINE__, #x); return 1; } } while (0)
int main(int argc, char **argv) {
    (void)argc;
    const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    /* HPLG: two entries, the first for Switch button 5 on pad 2, the second on pad 3 */
    uint8_t file[8 + 2 * (8 + 8 + 8)];
    memcpy(file, "HPLG", 4);
    file[4] = 2; file[5] = file[6] = file[7] = 0;
    size_t at = 8;
    for (int i = 0; i < 2; i++) {
        file[at] = 5; file[at + 1] = (uint8_t)(2 + i); file[at + 2] = file[at + 3] = 0;
        file[at + 4] = 1; file[at + 5] = file[at + 6] = file[at + 7] = 0;
        uint32_t off = 100 + i * 16, len = 8;
        memcpy(file + at + 8, &off, 4);
        memcpy(file + at + 12, &len, 4);
        memcpy(file + at + 16, data, 8);
        at += 24;
    }
    /* the base runs: two entries, numbered from 0 by add_run; the guide runs appended must come after them */
    Run *base = (Run *)malloc(4 * sizeof *base);
    size_t nb = 0, cap = 4;
    add_run(&base, &nb, &cap, 100, 8, data);
    add_run(&base, &nb, &cap, 200, 8, data);
    int bind[HOS_SW_N] = {0};
    bind[5] = 3;   /* Switch button 5 bound to pad 3: only the second guide entry is chosen */
    long gn = 0;
    uint8_t *g = guide_bin(argv[1], HOS_PROMPT_PS5, &gn);
    CHECK(g && gn == (long)sizeof file);
    size_t ng = 0;
    Run *more = texture_runs(g, gn, bind, &ng);
    CHECK(ng == 1 && more[0].off == 116);
    base = append_runs(base, nb, more, ng);
    CHECK(nb == 2 && ng == 1 && base[2].idx == 2 && base[2].off == 116);
    RUN *unused = NULL; (void)unused;
    puts("ok");
    return 0;
}
'''.replace("RUN *unused = NULL; (void)unused;\n", "")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="cc")
    a = p.parse_args()
    src = (ROOT / "host" / "prompts.c").read_text(encoding="utf-8")
    parts = {
        "run": next(l + "\n" for l in src.splitlines() if l.startswith("typedef struct { uint32_t off, len, idx;")),
        "order": block(src, "static int run_order("),
        "add": block(src, "static void add_run("),
        "rd32": next(l + "\n" for l in src.splitlines() if l.startswith("static uint32_t rd32le(")),
        "texruns": block(src, "static Run *texture_runs("),
        "face": next(l + "\n" for l in src.splitlines() if l.startswith("static const char *const faces[HOS_PROMPT_N]")),
        "texture_face": block(src, "static int texture_face("),
        "guide": block(src, "static uint8_t *guide_bin("),
        "append": block(src, "static Run *append_runs("),
        "readall": block,   # set below
    }
    parts["readall"] = HARNESS_READALL
    code = HARNESS % parts
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / "guide.c"
        c.write_text(code, encoding="utf-8")
        exe = Path(tmp) / "guide"
        f = Path(tmp) / "prompts" / "ps5" / "guide.bin"
        f.parent.mkdir(parents=True)
        # the same file the harness writes in memory is written here for read_all
        data8 = bytes([1, 2, 3, 4, 5, 6, 7, 8])
        header = b"HPLG" + struct.pack("<I", 2)
        entries = b"".join(bytes([5, 2 + i, 0, 0]) + struct.pack("<I", 1) + struct.pack("<II", 100 + i * 16, 8) + data8
                           for i in range(2))
        f.write_bytes(header + entries)
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)],
                       check=True)
        out = subprocess.run([str(exe), tmp + "/"], check=True, capture_output=True, text=True)
        print(out.stdout.strip())


if __name__ == "__main__":
    main()
