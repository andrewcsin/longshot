"""Game-free: a system mod's TypeScript is compiled ahead of its start, from its verified files, so the frame that starts
it compiles nothing on the game's thread (host/modapi/system.c modrt_system_prepare, host/modapi/ts.c modrt_ts_prepare and
modrt_ts_compile; the loader starts the preparation at modrt_start, on a thread of its own). A trusted module never comes
from the disk cache (anything that writes the game folder could change a record), so without this every start of Discord's
system mod, with no player mod and no Discord client, compiled its modules at its first frame.

The functions are cut out of the sources as they are (tests/srccut.py) and compiled with stand-ins: the compiler
(lsts_transform) counted and its output made up, the cache off, a sha-256 stand-in, the build's table one entry. Checks:

- a folder whose files hash to the table's: its .ts modules are compiled once, ahead; the trusted compile of each at the
  start then calls the compiler no more, and gives the same code and map, in no compile time;
- a trusted compile of other bytes than those prepared (the file changed since) compiles them, as before;
- a folder whose files are not the table's (one changed) prepares nothing: no unverified byte is compiled ahead;
- files that are not TypeScript (mod.json) are not compiled.

python -I -B tests/test_system_ts_prepared.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

HEAD = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif
#define LONGSHOT_TS 1
/* (the stand-ins: the compiler counted, its output "// js <rel>\n" and the source; the cache off; a sha-256 stand-in) */
static int compiles;
int lsts_transform(const char *src, size_t len, const char *filename, int is_tsx, char **out, size_t *out_len, char **map,
                   size_t *map_len, char **err) {
    (void)is_tsx;
    compiles++;
    *err = NULL;
    const size_t hl = strlen(filename) + 8;
    *out = (char *)malloc(hl + len + 1);
    *out_len = (size_t)snprintf(*out, hl + 1, "// js %s\n", filename);
    memcpy(*out + *out_len, src, len), *out_len += len, (*out)[*out_len] = 0;
    *map = (char *)malloc(3), memcpy(*map, "{}", 3), *map_len = 2;
    return 1;
}
void lsts_free(char *p) { free(p); }
const char *lsts_version(void) { return "oxc 0 (test)"; }
static int64_t modrt_cpu_ns(void) { return 0; }
static int modcache_path(const char *name, char *path, size_t cap, int make) { (void)name, (void)path, (void)cap, (void)make; return 0; }
static int cache_read(const char *path, const char *key, char **code, size_t *cl, char **map, size_t *ml) {
    (void)path, (void)key, (void)code, (void)cl, (void)map, (void)ml;
    return 0;
}
static void cache_write(const char *dir, const char *path, const char *key, const char *code, size_t cl, const char *map,
                        size_t ml) {
    (void)dir, (void)path, (void)key, (void)code, (void)cl, (void)map, (void)ml;
}
static void mod_sha256(const void *data, size_t n, char hex[65]) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ ((const unsigned char *)data)[i]) * 0x100000001b3ull;
    snprintf(hex, 65, "%016llx%048d", (unsigned long long)h, 0);
}
/* (host/modapi/files.c's read, as plain as the check needs: root/rel whole, a NUL after it) */
static char *modrt_read_file(const char *root, const char *rel, size_t max, size_t *len, char *why, size_t why_cap) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "rb");
    if (!f) return snprintf(why, why_cap, "%s: not there", rel), NULL;
    char *d = (char *)malloc(max + 1);
    *len = fread(d, 1, max, f);
    d[*len] = 0;
    fclose(f);
    return d;
}
/* (the build's table: one system mod, its tree hash the check's to set) */
typedef struct { const char *name; const char *sha256; unsigned flags; const char *legacy_switch; } ModRtSystemMod;
static char table_sha[65];
static const ModRtSystemMod table_entry = {"discord", table_sha, 3u, 0};
static const ModRtSystemMod *entry_of(const char *name) { return !strcmp(name, "discord") ? &table_entry : NULL; }
'''

MAIN = r'''
static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *d = (char *)malloc(1 << 16);
    *n = fread(d, 1, 1 << 16, f);
    d[*n] = 0;
    fclose(f);
    return d;
}
/* a trusted compile of folder/rel as runtime.c does it at the start: "compile <rel> <calls> <code ok> <ns>" */
static void start_compile(const char *folder, const char *rel) {
    char path[1200], why[300];
    snprintf(path, sizeof path, "%s/%s", folder, rel);
    size_t n = 0, cl = 0, ml = 0;
    char *src = slurp(path, &n), *map = NULL;
    int64_t ns = -1;
    const int before = compiles;
    char *code = modrt_ts_compile(rel, src, n, 1, &cl, &map, &ml, &ns, why, sizeof why);
    char want[1 << 16];
    const int wl = snprintf(want, sizeof want, "// js %s\n%s", rel, src);
    printf("compile %s %d %d %lld\n", rel, compiles - before,
           code && cl == (size_t)wl && !memcmp(code, want, cl) && map && ml == 2 && !strcmp(map, "{}"), (long long)ns);
    free(code), free(map), free(src);
}
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const char *folder = argv[1];
    char why[300];
    if (!tree_hash(folder, table_sha, why, sizeof why, NULL, NULL)) return printf("hash: %s\n", why), 3;
    int before = compiles;
    int prepared = modrt_system_prepare(folder, "discord");   /* (called before the count is read: an argument's order is the
                                                                compiler's) */
    printf("prepare %d %d\n", prepared, compiles - before);
    start_compile(folder, "src/main.ts");
    start_compile(folder, "src/util.ts");
    /* (a file changed since: the start compiles what is there now; a preparation of the changed folder prepares nothing) */
    char path[1200];
    snprintf(path, sizeof path, "%s/src/util.ts", folder);
    FILE *f = fopen(path, "ab");
    fputs("export const more = 2;\n", f);
    fclose(f);
    start_compile(folder, "src/util.ts");
    before = compiles;
    prepared = modrt_system_prepare(folder, "discord");
    printf("prepare %d %d\n", prepared, compiles - before);
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("test_system_ts_prepared: FAIL: " + what)


def source():
    ts = (ROOT / "host/modapi/ts.c").read_text(encoding="utf-8")
    system = (ROOT / "host/modapi/system.c").read_text(encoding="utf-8")
    cut = [between(system, "#define SYSTEM_FILES", "#ifdef MODRT_SYSTEM_TEST"),
           block(ts, "int modrt_ts_is(const char *name) {"),
           block(ts, "static int say(char *why, size_t cap, const char *fmt, ...) {"),
           block(ts, "static void key_of(const char *version, const char *rel, int tsx, const char *src, size_t len, "
                     "char hex[65]) {"),
           between(ts, "/* (longshot) A system mod's modules compiled ahead of its start", "#endif   /* (the modules prepared) */"),
           block(ts, "void modrt_ts_prepare(const char *rel, const char *src, size_t len) {"),
           block(ts, "char *modrt_ts_compile(const char *rel, const char *src, size_t len, int trusted, size_t *code_len, "
                     "char **map,"),
           between(system, "enum { ENT_FILE, ENT_DIR, ENT_OTHER };", "/* Whether the folder is the system mod `name`"),
           block(system, "int modrt_system_prepare(const char *folder, const char *name) {")]
    return HEAD + "\n".join(cut) + MAIN


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="system-ts-prepared-") as tmp:
        tmp = Path(tmp)
        (tmp / "prep.c").write_text(source(), encoding="utf-8")
        exe = tmp / ("prep.exe" if sys.platform == "win32" else "prep")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-o", str(exe), str(tmp / "prep.c")],
                       check=True)
        mod = tmp / "system_mods" / "discord"
        (mod / "src").mkdir(parents=True)
        (mod / "mod.json").write_text('{"id": "system/discord"}\n', encoding="utf-8")
        (mod / "src/main.ts").write_text('import { x } from "./util.ts";\nconst a: number = x;\n', encoding="utf-8")
        (mod / "src/util.ts").write_text("export const x: number = 1;\n", encoding="utf-8")
        out = subprocess.run([str(exe), str(mod)], capture_output=True, text=True).stdout
    lines = out.splitlines()
    check(len(lines) == 5, "the fixture's lines:\n" + out)
    check(lines[0] == "prepare 2 2", "a verified folder's two .ts modules (and not mod.json) are not compiled ahead, once "
          "each:\n" + out)
    check(lines[1] == "compile src/main.ts 0 1 0" and lines[2] == "compile src/util.ts 0 1 0",
          "the start compiles a system mod's prepared modules again on the game's thread (or not to the same code):\n" + out)
    print("ok: a verified system mod's TypeScript is compiled ahead; its start compiles nothing, and gets the same code")
    check(lines[3] == "compile src/util.ts 1 1 0", "a module changed since its preparation is not compiled as it is "
          "now:\n" + out)
    check(lines[4] == "prepare 0 0", "a folder whose files are not the build's was compiled ahead:\n" + out)
    print("ok: a module changed since is compiled at the start; a folder that is not the build's prepares nothing")
    print("PASS: a system mod's TypeScript is prepared ahead of its start, from its verified files only")


if __name__ == "__main__":
    main()
