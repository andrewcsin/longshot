"""A content mod's outputs written inside the Windows sandbox, without a game (host/modapi/content.c make_dirs).

The content stage writes what a content module makes under the game folder's modcache/content/ (write_all, after
make_dirs makes the folders above the file). The script mods' sandbox (an AppContainer) lets the game write in the game
folder's modcache but neither make nor read the folders above the game folder: the user's own (C:\\, C:\\Users, ...).
make_dirs walked the path from the drive down and gave up at the first folder it could neither make nor see, so no
output was written ("mods: content: cannot write ...", the mod's content not made, its flags missing: on Windows,
tests/game-features/flags' own-flag test).

make_dir and make_dirs are cut from the real source (tests/srccut.py) and compiled with a file system of stand-ins:
folders that exist, and folders that exist but the sandbox hides (CreateDirectoryA refused, GetFileAttributesA none).

- inside the sandbox: an output under modcache, its new folders made below the hidden ones;
- with nothing hidden: the same, as before;
- a folder that cannot be made (under a hidden one, which the sandbox lets nothing make in): refused.

    python -I tests/test_content_sandbox_dirs.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block   # noqa: E402

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned long DWORD;
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10

/* the stand-in file system: folders that exist, and which of them the sandbox hides */
static char dirs[64][128];
static int hidden[64], ndirs, made;
static int find(const char *p) {
    for (int i = 0; i < ndirs; i++)
        if (!strcmp(dirs[i], p)) return i;
    return -1;
}
static void add(const char *p, int hide) { snprintf(dirs[ndirs], sizeof dirs[0], "%s", p), hidden[ndirs++] = hide; }
static int CreateDirectoryA(const char *p, void *sa) {
    (void)sa;
    if (find(p) >= 0) return 0;   /* (there already, or hidden: refused either way) */
    char parent[128];
    snprintf(parent, sizeof parent, "%s", p);
    char *slash = strrchr(parent, '\\');
    if (!slash) return 0;
    *slash = 0;
    const int at = find(parent);
    if (at < 0 || hidden[at]) return 0;   /* (no parent, or one the sandbox hides: nothing is made in it) */
    add(p, 0), made++;
    return 1;
}
static DWORD GetFileAttributesA(const char *p) {
    const int at = find(p);
    return at >= 0 && !hidden[at] ? FILE_ATTRIBUTE_DIRECTORY : INVALID_FILE_ATTRIBUTES;
}

@CUT@

#define CHECK(x) do { if (!(x)) { printf("FAIL: %s\n", #x); return 1; } } while (0)
static void sandbox(int hide) {
    ndirs = made = 0;
    add("C:", hide), add("C:\\Users", hide), add("C:\\Users\\me", hide), add("C:\\Users\\me\\Longshot", hide);
    add("C:\\Users\\me\\Longshot\\game", 0), add("C:\\Users\\me\\Longshot\\game\\modcache", 0);
}
int main(void) {
    const char *out = "C:\\Users\\me\\Longshot\\game\\modcache\\content\\0123.new\\patches\\flags.json";
    sandbox(1);
    CHECK(make_dirs(out) == 1);
    CHECK(made == 3 && find("C:\\Users\\me\\Longshot\\game\\modcache\\content\\0123.new\\patches") >= 0);
    sandbox(0);
    CHECK(make_dirs(out) == 1 && made == 3);
    sandbox(1);
    CHECK(make_dirs("C:\\Users\\me\\Elsewhere\\file.json") == 0);
    printf("ok\n");
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    src = (ROOT / "host" / "modapi" / "content.c").read_text(encoding="utf-8")
    cut = block(src, "static int make_dir(const char *p) {") + "\n" + block(src, "static int make_dirs(const char *path) {")
    with tempfile.TemporaryDirectory(prefix="content-dirs-") as tmp:
        tmp = Path(tmp)
        c = tmp / "t.c"
        c.write_text(HARNESS.replace("@CUT@", cut), encoding="utf-8")
        exe = tmp / ("t.exe" if os.name == "nt" else "t")
        subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "make_dirs inside the sandbox: %s%s" % (r.stdout, r.stderr))
    print("PASS: a content mod's output folders made under modcache though the sandbox hides the folders above the game")


if __name__ == "__main__":
    main()
