"""Game-free: a host path as Windows' W calls get it, by one rule for every file Longshot opens itself (host/nn_fs.c's
opens, host/zs.c's reads of .zs files, content.read's look at a map's files in host/modapi/content_read.c). A long path
(240 characters or more) gets the extended-length prefix \\\\?\\ (\\\\?\\UNC\\ for a share), its / made \\ and a run of
separators made one, so a game folder deep enough that a file passes 260 characters is still read with no long-paths
setting; a long relative path is made absolute first; a short path, or one already prefixed, is as it is.

The Windows code is cut out of the real sources (tests/srccut.py: zs.c's open_file, content_read.c's kind_of and what it
calls) and compiled here with stand-ins for the W calls that record the path they are given (a UTF-8 to UTF-16 stand-in of
ASCII, a current folder of C:\\cwd), so the rule runs on Linux too.

    python -I -B tests/test_host_path_w.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

HEAD = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
typedef uint32_t DWORD;
#define CP_UTF8 65001u
#define MB_ERR_INVALID_CHARS 8u
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
static int MultiByteToWideChar(unsigned cp, DWORD flags, const char *s, int n, wchar_t *w, int cap) {
    (void)cp, (void)flags;
    const int len = n < 0 ? (int)strlen(s) + 1 : n;   /* (ASCII here: a byte a character) */
    if (!w || !cap) return len;
    if (cap < len) return 0;
    for (int i = 0; i < len; i++) w[i] = (wchar_t)(unsigned char)s[i];
    return len;
}
static DWORD GetFullPathNameW(const wchar_t *p, DWORD cap, wchar_t *out, wchar_t **file) {
    (void)file;
    const wchar_t *cwd = L"C:\\cwd\\";
    const DWORD need = (DWORD)(wcslen(cwd) + wcslen(p) + 1);
    if (cap < need) return need;
    wcscpy(out, cwd), wcscat(out, p);
    return need - 1;
}
static wchar_t seen[70000];
static FILE *_wfopen(const wchar_t *p, const wchar_t *m) { (void)m; wcscpy(seen, p); return NULL; }
static DWORD GetFileAttributesW(const wchar_t *p) { wcscpy(seen, p); return INVALID_FILE_ATTRIBUTES; }
static void said(const char *what) {
    printf("%s ", what);
    for (const wchar_t *q = seen; *q; q++) putchar((int)*q);
    printf("\n");
    seen[0] = 0;
}
#define _WIN32 1
#if __has_include("hos_path_w.h")
#include "hos_path_w.h"
#endif
'''

MAIN = r'''
#undef _WIN32
int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        open_file(argv[i]);
        said("open");
        kind_of(argv[i]);
        said("kind");
    }
    return 0;
}
'''


def cases():
    d, u, r = "d" * 250, "u" * 250, "r" * 250
    return [
        ("C:/games/romfs/Pack/ZsDic.pack.zs", "C:/games/romfs/Pack/ZsDic.pack.zs"),   # (short: as it is)
        ("C:/games/%s/Banc/x.zs" % d, "\\\\?\\C:\\games\\%s\\Banc\\x.zs" % d),
        ("C:\\g\\\\%s//x.zs" % d, "\\\\?\\C:\\g\\%s\\x.zs" % d),
        ("\\\\srv\\share\\%s\\x.zs" % u, "\\\\?\\UNC\\srv\\share\\%s\\x.zs" % u),
        ("//srv/share/%s/x.zs" % u, "\\\\?\\UNC\\srv\\share\\%s\\x.zs" % u),
        ("romfs/%s/x.zs" % r, "\\\\?\\C:\\cwd\\romfs\\%s\\x.zs" % r),
        ("\\\\?\\C:\\%s\\x.zs" % d, "\\\\?\\C:\\%s\\x.zs" % d),   # (already extended: as it is)
    ]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    a = p.parse_args()
    zs = (ROOT / "host/zs.c").read_text(encoding="utf-8")
    cr = (ROOT / "host/modapi/content_read.c").read_text(encoding="utf-8")
    cut = block(zs, "static FILE *open_file(const char *path) {") + "\n"
    if "static wchar_t *wide(const char *s) {" in cr:   # (content_read.c's own conversion, where it has one)
        cut += block(cr, "static wchar_t *wide(const char *s) {") + "\n"
    cut += block(cr, "static int kind_of(const char *path) {") + "\n"
    with tempfile.TemporaryDirectory(prefix="path-w-") as tmp:
        tmp = Path(tmp)
        (tmp / "main.c").write_text(HEAD + cut + MAIN, encoding="utf-8")
        exe = tmp / "path_w"
        subprocess.run([a.cc, "-std=gnu11", "-w", "-I", str(ROOT / "host"), str(tmp / "main.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe), *[c for c, _ in cases()]], capture_output=True, text=True, timeout=60)
        if r.returncode:
            raise SystemExit("test_host_path_w: the harness failed (exit %d)\n%s" % (r.returncode, r.stderr))
        got = r.stdout.splitlines()
    failures = []
    for i, (path, want) in enumerate(cases()):
        for k, what in enumerate(("open (zs.c open_file)", "look (content_read.c kind_of)")):
            line = got[2 * i + k] if 2 * i + k < len(got) else ""
            have = line.split(" ", 1)[1] if " " in line else ""
            if have != want and not (i == 0 and have == want.replace("/", "\\")):   # (short: / or \\, either)
                failures.append("%s of %s...%s (%d characters): %s...%s, not %s...%s" % (
                    what, path[:16], path[-8:], len(path), have[:18], have[-8:], want[:18], want[-8:]))
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: a host path for the W calls, by one rule: long ones extended (a drive, a share, a relative path), short as they are")
    return 0


if __name__ == "__main__":
    sys.exit(main())
