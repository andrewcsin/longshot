"""Game-free: hot reload's rebuild of the files a start serves while the game runs (host/mods.c hos_mods_hot,
host/romfs_layers.c's two tables; Modding API spec 7.6, "content patches reload too"), and host/mods.c's side of what the
watch tells (hot_watch_changed: the rescan of the mods folder and mods.json read again). On made-up files (no game data),
host/mods.c as it is over a game folder, kept running between the steps (commands on its stdin), checks:

- by default (every player) the folders of the mods whose files the start serves are watched (a typed patch's mod, a whole
  file's; not a mod that is off); with HOS_MODS_WATCH=0 none is, a rebuild is refused, and a changed patch is seen only at
  the next start;
- a typed patch changed: the next open of its file gets a new file with the new value, while the old file stays on disk (an
  open file keeps it) and a reader that held the old table through the rebuild still gets the old answer from it; the old
  table is kept while that reader holds it and freed once it lets go;
- a patch of a pack member changed: the pack is made again with the new member, served from the next open;
- a mod's own whole file edited in place (the same name) counts as changed, by its size and last write;
- the resource size table: a change that needs a larger entry than the table the game read at the start keeps the old file
  until the next start, said in the log and on the Mods tab; one that fits is served anew, and the tab says "applies on
  next load";
- the list's order changed since the start (the Mods tab's move): nothing is rebuilt, and the tab says the next start; moved
  back, a rebuild runs again;
- readers on four threads opening the changed paths through a hundred rebuilds each always get a file that is there and
  reads as one of the patch's two versions, and no table is freed while one of them can hold it (built with
  AddressSanitizer where the compiler has it: a table freed early is a use after free);
- the texture packs' upscale thread (host/texture_packs.c) starts after romfs_counted and resolves through
  hos_romfs_resolve alone (its source);
- the rescan (what host/modapi/watch.c hands over once the mods folder has been quiet: tests/modrt_stub.py keeps the function
  for this check to call): a mod folder made while the game runs is listed and its files served from the next open; a
  folder staged under a '.' name is not, until it is moved into place; a mod removed is marked and its files are the
  game's again; put back where it was (the launcher reinstalling it), it is looked at again on its own row and served; a mod's ExeFS code or cheats changed say "restart needed" on its row (and back when undone); mods.json
  changed by another program switches the mods as it says, this run's own write of it changes nothing; the shape of the
  mods folder (the walk where no notices can be had) changes with a mod's files and not without.

Linux and Windows (host/mods.c over Windows' own file calls there; the readers are threads of the C runtime's).

python -I -B tests/test_mods_hot.py [--cc gcc]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mods_archives as arch  # noqa: E402  (its made-up archives and its build of host/mods.c over folders)
import test_mod_patch as tp  # noqa: E402  (its made-up BYML and patch files)

WINDOWS = os.name == "nt"
LOOSE = tp.LOOSE
MEMBER = tp.MEMBER
PA = tp.PA
WHOLE = "Model/Made_Up.bin"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mods_hot: FAIL: " + what)


MAIN = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <process.h>
typedef HANDLE Thread;
#define THREAD_FN unsigned __stdcall
static void start(Thread *t, unsigned (__stdcall *fn)(void *), void *arg) { *t = (HANDLE)_beginthreadex(NULL, 0, fn, arg, 0, NULL); }
static void join(Thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
#include <sys/stat.h>
typedef pthread_t Thread;
#define THREAD_FN void *
static void start(Thread *t, void *(*fn)(void *), void *arg) { pthread_create(t, NULL, fn, arg); }
static void join(Thread t) { pthread_join(t, NULL); }
#endif
static int quiet;   /* (the stress's rebuilds: their lines left out) */
void hos_log(const char *f, ...) {
    if (__atomic_load_n(&quiet, __ATOMIC_RELAXED)) return;
    va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap);
}
int64_t hos_now_ns(void) { return 0; }
int hos_regions(uint64_t (*out)[2], int cap) { (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
uint32_t hos_prompts_font_entry(uint32_t entry) { (void)entry; return 0; }   /* (prompts.c: no prompts' font) */
const char *hos_options_file(void) { return ""; }
const char *hos_romfs_dir;
void hos_mods_init(const char *image_path);
int hos_romfs_resolve(const char *rel, char *out, size_t cap);
int hos_mods_count(void);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
void hos_mod_edit(int i, int op);
int hos_mods_hot(const char *const *roots, int n);
int hos_mods_hot_folder(int i, const char **path);
uint64_t hos_mods_changed(void);
typedef void ModRtWatchChanged(int list, int root, const char *const *roots, int n);
typedef unsigned long long ModRtWatchShape(const char *root);
extern ModRtWatchChanged *modrt_stub_changed;   /* (tests/modrt_stub.py: what host/mods.c gave modrt_watch_start) */
extern ModRtWatchShape *modrt_stub_shape;
const void *romfs_hold(void);
int romfs_hold_resolve(const void *held, const char *rel, char *out, size_t cap);
void romfs_release(void);
void romfs_reclaim(void);
int romfs_retired(void);

/* ---- the stress: readers on threads while the main thread rebuilds */
static int stop, nrels;
static char rels[4][512], want[2][64];   /* (the paths opened; the bytes a served file of the first holds, one of two) */
static long reads, bad;
static char bad_what[1024];
static THREAD_FN reader(void *arg) {
    (void)arg;
    char out[4096], buf[8192];
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        for (int r = 0; r < nrels; r++) {
            int ok = hos_romfs_resolve(rels[r], out, sizeof out) == 1;
#ifndef _WIN32
            for (char *c = out; *c; c++) if (*c == '\\') *c = '/';   /* (a mod's own file: host/posix's separators) */
#endif
            FILE *f = ok ? fopen(out, "rb") : NULL;
            size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
            if (f) fclose(f);
            ok = ok && f && n;
            if (ok && r == 0) {   /* (the patched file: one of its two versions, whole) */
                int seen = 0;
                for (int w = 0; w < 2; w++)
                    for (size_t i = 0; i + strlen(want[w]) <= n && !seen; i++) seen = !memcmp(buf + i, want[w], strlen(want[w]));
                ok = seen;
            }
            __atomic_add_fetch(&reads, 1, __ATOMIC_RELAXED);
            if (!ok && __atomic_add_fetch(&bad, 1, __ATOMIC_RELAXED) == 1)
                snprintf(bad_what, sizeof bad_what, "%s -> %s (%zu bytes)", rels[r], out, n);
        }
    }
    return 0;
}

static int copy_file(const char *from, const char *to, int k) {
    FILE *a = fopen(from, "rb"), *b = a ? fopen(to, "wb") : NULL;
    char buf[65536];
    size_t n;
    while (a && b && (n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
    if (a) fclose(a);
    if (b) fclose(b);
#ifndef _WIN32
    struct timespec ts[2] = {{1700000000 + k, 0}, {1700000000 + k, 0}};   /* (another last write each time) */
    utimensat(0, to, ts, 0);
#else
    HANDLE h = CreateFileA(to, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        ULONGLONG t = 133000000000000000ull + (ULONGLONG)k * 10000000ull;
        FILETIME ft = {(DWORD)t, (DWORD)(t >> 32)};
        SetFileTime(h, NULL, NULL, &ft);
        CloseHandle(h);
    }
#endif
    return a && b;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    hos_romfs_dir = getenv("TEST_ROMFS");
    hos_mods_init(NULL);
    char line[8192], out[4096];
    const void *held = NULL;
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        char *arg = strchr(line, ' ');
        if (arg) *arg++ = 0;
        if (!strcmp(line, "open")) {
            printf("open %s: %s\n", arg, hos_romfs_resolve(arg, out, sizeof out) ? out : "(the game's)");
        } else if (!strcmp(line, "hold")) {
            held = romfs_hold();
        } else if (!strcmp(line, "held")) {
            printf("held %s: %s\n", arg, held && romfs_hold_resolve(held, arg, out, sizeof out) ? out : "(the game's)");
        } else if (!strcmp(line, "release")) {
            romfs_release();
            held = NULL;
        } else if (!strcmp(line, "hot")) {
            const char *roots[1] = {arg};
            printf("hot %d\n", hos_mods_hot(roots, 1));
        } else if (!strcmp(line, "retired")) {
            romfs_reclaim();
            printf("retired %d\n", romfs_retired());
        } else if (!strcmp(line, "changed")) {   /* "changed <list 0|1> <root 0|1> [<folder>...]": the watch's acquire phase */
            char *tok[18];
            int nt = 0;
            for (char *t = arg ? strtok(arg, " ") : NULL; t && nt < 18; t = strtok(NULL, " ")) tok[nt++] = t;
            if (!modrt_stub_changed || nt < 2) printf("changed none\n");
            else modrt_stub_changed(atoi(tok[0]), atoi(tok[1]), (const char *const *)tok + 2, nt - 2);
        } else if (!strcmp(line, "shape")) {
            printf("shape %llu\n", modrt_stub_shape ? modrt_stub_shape(arg) : 0ull);
        } else if (!strcmp(line, "restart")) {
            printf("restart %d\n", hos_mods_changed() != 0);
        } else if (!strcmp(line, "folders")) {
            const char *p;
            for (int i = 0; hos_mods_hot_folder(i, &p); i++) printf("folder %s\n", p);
        } else if (!strcmp(line, "move")) {   /* (the Mods tab's move: "move <i> <2 up | 3 down>") */
            int i = 0, op = 0;
            if (arg && sscanf(arg, "%d %d", &i, &op) == 2) hos_mod_edit(i, op);
        } else if (!strcmp(line, "notes")) {
            for (int i = 0; i < hos_mods_count(); i++) {
                const char *name, *detail, *note;
                int on;
                if (hos_mod_info(i, &name, &detail, &note, &on)) printf("mod %s: %s\n", name, note);
            }
        } else if (!strcmp(line, "stress")) {
            /* "stress <rebuilds> <root> <patch file> <version a> <version b> <want a> <want b> <rel>..." */
            char *tok[16];
            int nt = 0;
            for (char *t = strtok(arg, " "); t && nt < 16; t = strtok(NULL, " ")) tok[nt++] = t;
            const int rounds = atoi(tok[0]);
            snprintf(want[0], sizeof want[0], "%s", tok[5]), snprintf(want[1], sizeof want[1], "%s", tok[6]);
            for (nrels = 0; nrels + 7 < nt && nrels < 4; nrels++) snprintf(rels[nrels], sizeof rels[nrels], "%s", tok[7 + nrels]);
            Thread t[4];
            __atomic_store_n(&quiet, 1, __ATOMIC_RELAXED);
            const char *roots[1] = {tok[1]};
            copy_file(tok[3], tok[2], 1);   /* (version a served before the readers start) */
            hos_mods_hot(roots, 1);
            for (int i = 0; i < 4; i++) start(&t[i], reader, NULL);
            int served = 0, most = 0;
            for (int k = 0; k < rounds; k++) {
                copy_file(tok[3 + ((k + 1) & 1)], tok[2], k + 2);
                served += hos_mods_hot(roots, 1) > 0;
                const int r = romfs_retired();
                most = r > most ? r : most;
            }
            __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
            for (int i = 0; i < 4; i++) join(t[i]);
            __atomic_store_n(&quiet, 0, __ATOMIC_RELAXED);
            romfs_reclaim();
            printf("stress rebuilds %d served %d reads %ld bad %ld (%s) most-retired %d retired %d\n", rounds, served, reads,
                   bad, bad_what, most, romfs_retired());
        }
        printf(".\n");
    }
    return 0;
}
'''


class Game:
    """host/mods.c started in the game folder g, kept running: each command's lines back"""

    def __init__(self, exe, g, watch, extra_env=None):
        env = dict(os.environ, HOS_MODS=str(g / "mods"), TEST_ROMFS=str(g / "romfs"), TEST_GAME_EXE=str(exe),
                   ASAN_OPTIONS="detect_leaks=0", **(extra_env or {}))
        env.pop("HOS_MODS_WATCH", None)
        if not watch:
            env["HOS_MODS_WATCH"] = "0"
        self.p = subprocess.Popen([str(exe)], env=env, cwd=g, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True)
        self.start = [ln for ln in self.cmd("folders") if ln.startswith("folder ")]   # (the start's log lines left out)

    def cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        got = []
        while True:
            ln = self.p.stdout.readline()
            if not ln:
                err = self.p.stderr.read()
                raise SystemExit("test_mods_hot: FAIL: the fixture stopped at %r\n%s\n%s" % (line, "\n".join(got), err))
            ln = ln.rstrip("\n")
            if ln == ".":
                return got
            got.append(ln)

    def open(self, rel):
        return [ln for ln in self.cmd("open " + rel) if ln.startswith("open ")][0].split(": ", 1)[1]

    def notes(self):
        return {ln[4:].split(": ", 1)[0]: ln.split(": ", 1)[1] for ln in self.cmd("notes") if ln.startswith("mod ")}

    def hot(self, root):
        lines = self.cmd("hot " + str(root))
        return int([ln for ln in lines if ln.startswith("hot ")][0].split()[1]), "\n".join(lines)

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=60)
        check(self.p.returncode == 0, "the fixture exited %d\n%s" % (self.p.returncode, self.p.stderr.read()))


def touch_later(path, k):
    t = 1700000000 + 1000 + k
    os.utime(path, (t, t))


def member_of(served, what):
    nodes = arch.read_sarc(arch.unframe(Path(served).read_bytes(), what), what)
    return {n: d for n, d, _, _ in nodes}[MEMBER]


def hot_checks(built, tmp):
    g = tmp / "game"
    romfs, m = g / "romfs", g / "mods"
    base = {"Life": tp.I(10), "Speed": tp.F(1.0), "Name": "Octorok", "Drops": [{"Name": "Rupee"}]}
    shared = {"Power": tp.I(3), "Range": tp.F(2.0)}
    arch.put(romfs / LOOSE, tp.byml(base))
    arch.put(romfs / PA, arch.raw_frame(arch.sarc({MEMBER: tp.byml(shared), "Other/A.bin": b"a" * 20})))
    arch.put(romfs / WHOLE, b"g" * 64)
    arch.put(romfs / arch.TABLE, arch.raw_frame(arch.restbl({LOOSE: 4000, MEMBER: 3000, PA[:-3]: 9000, WHOLE: 1000})))

    def put_patch(mod, name, p, k=0):
        path = m / mod / "patches" / name
        arch.put(path, json.dumps(p, indent=1).encode())
        (m / mod / "romfs").mkdir(parents=True, exist_ok=True)
        touch_later(path, k)
        return path
    life = put_patch("01-life", "octorok.json", tp.patch(tp.op("set", "Life", 20), target=LOOSE))
    put_patch("02-member", "shared.json", tp.patch(tp.op("set", "Power", 9), target=MEMBER))
    arch.put(m / "03-whole/romfs" / WHOLE, b"w" * 64)
    put_patch("04-off", "octorok.json", tp.patch(tp.op("set", "Speed", 4.0), target=LOOSE))
    arch.write_list(g, [("01-life", True), ("02-member", True), ("03-whole", True), ("04-off", False)])
    exe = g / built.name
    shutil.copy2(built, exe)

    # with the watching off (HOS_MODS_WATCH=0): nothing watched, a rebuild refused, the change waits for the next start
    game = Game(exe, g, watch=False)
    check(not game.start, "folders watched with HOS_MODS_WATCH=0: %s" % game.start)
    first = game.open(LOOSE)
    check(tp.read_byml(Path(first).read_bytes())["Life"] == tp.I(20), "the start's patched file")
    put_patch("01-life", "octorok.json", tp.patch(tp.op("set", "Life", 25), target=LOOSE), k=1)
    n, out = game.hot(m / "01-life")
    check(n == -1 and game.open(LOOSE) == first, "a rebuild with the watching off: %d, %s\n%s" % (n, game.open(LOOSE), out))
    check(game.cmd("changed 0 1") == ["changed none"], "the watch started with HOS_MODS_WATCH=0")
    game.close()
    print("ok: with HOS_MODS_WATCH=0 no folder is watched, a rebuild is refused, a changed patch waits for the next start")

    put_patch("01-life", "octorok.json", tp.patch(tp.op("set", "Life", 20), target=LOOSE), k=2)
    game = Game(exe, g, watch=True)
    folders = sorted(Path(ln.split(" ", 1)[1].replace("\\", "/")).name for ln in game.start)
    check(folders == ["01-life", "02-member", "03-whole"], "the folders watched by default: %s" % folders)
    p1 = game.open(LOOSE)
    check(tp.read_byml(Path(p1).read_bytes())["Life"] == tp.I(20) and "/modcache/files/" in p1.replace("\\", "/"),
          "the start's patched file: %s" % p1)
    # a typed patch changed (the same size): served anew; a reader holding the old table keeps the old answer
    game.cmd("hold")
    put_patch("01-life", "octorok.json", tp.patch(tp.op("set", "Life", 25), target=LOOSE), k=3)
    n, out = game.hot(m / "01-life")
    p2 = game.open(LOOSE)
    check(n >= 1 and p2 != p1 and tp.read_byml(Path(p2).read_bytes())["Life"] == tp.I(25),
          "a changed patch: %d paths, served %s\n%s" % (n, p2, out))
    check(Path(p1).is_file() and tp.read_byml(Path(p1).read_bytes())["Life"] == tp.I(20), "the old file is gone or changed")
    check("log: mods: hot reload: %s changed: served anew from its next load" % LOOSE in out, "the log's line:\n" + out)
    held = [ln for ln in game.cmd("held " + LOOSE) if ln.startswith("held ")][0].split(": ", 1)[1]
    check(held == p1, "the held table answers %s, not the old %s" % (held, p1))
    check(game.cmd("retired") == ["retired 1"], "the old table is not kept while it is held")
    game.cmd("release")
    check(game.cmd("retired") == ["retired 0"], "the old table is not freed once let go")
    notes = game.notes()
    check("applies on next load" in notes["01-life"], "01-life's line: " + notes["01-life"])
    check("changed" not in notes["04-off"], "04-off's line: " + notes["04-off"])
    print("ok: a changed typed patch is served anew from the next open, the old file stays for an open one, a reader holding "
          "the old table keeps its answer and the table until it lets go; the tab says \"applies on next load\"")

    # a pack member's patch changed: the pack made again
    pa1 = game.open(PA)
    check(tp.read_byml(member_of(pa1, PA))["Power"] == tp.I(9), "the start's pack")
    put_patch("02-member", "shared.json", tp.patch(tp.op("set", "Power", 7), target=MEMBER), k=4)
    n, out = game.hot(m / "02-member")
    pa2 = game.open(PA)
    check(n >= 1 and pa2 != pa1 and tp.read_byml(member_of(pa2, PA))["Power"] == tp.I(7),
          "a member's changed patch: %d, %s\n%s" % (n, pa2, out))
    check(tp.read_byml(member_of(pa1, PA))["Power"] == tp.I(9), "the old pack changed")
    # a mod's own whole file edited in place
    w = m / "03-whole/romfs" / WHOLE
    w.write_bytes(b"W" * 64)
    touch_later(w, 5)
    n, out = game.hot(m / "03-whole")
    check(n == 1 and "log: mods: hot reload: %s changed: served anew" % WHOLE in out and
          Path(game.open(WHOLE).replace("\\", "/")).read_bytes() == b"W" * 64, "a whole file edited in place: %d\n%s" % (n, out))
    print("ok: a pack member's changed patch makes the pack again; a mod's own file edited in place counts by its size and "
          "last write")

    # the size table: a change that grows the file past its entry waits for the next start
    put_patch("01-life", "octorok.json", tp.patch(tp.op("set", "Life", 25), tp.op("add", "Drops/-", {"Name": "Bomb"}),
                                                  target=LOOSE), k=6)
    n, out = game.hot(m / "01-life")
    check(n == 0 and game.open(LOOSE) == p2, "a grown file: %d paths served, %s\n%s" % (n, game.open(LOOSE), out))
    check("log: mods: hot reload: %s changed, and needs a larger entry in the resource size table than the game read at the "
          "start: its old bytes are served until the next start" % LOOSE in out, "the log:\n" + out)
    check("the old bytes stay until a restart" in game.notes()["01-life"], "01-life's line: " + game.notes()["01-life"])
    print("ok: a change that needs a larger size table entry than the game read keeps the old file until the next start, "
          "said in the log and on the tab")

    # the list moved since the start: nothing rebuilt; moved back: rebuilt again
    put_patch("01-life", "octorok.json", tp.patch(tp.op("set", "Life", 27), target=LOOSE), k=7)
    game.cmd("move 0 3")
    n, out = game.hot(m / "01-life")
    notes = game.notes()
    check(n == -1 and game.open(LOOSE) == p2 and "apply at the next start" in notes["01-life"],
          "a rebuild after a move: %d\n%s\n%s" % (n, out, notes["01-life"]))
    game.cmd("move 1 2")
    n, out = game.hot(m / "01-life")
    p3 = game.open(LOOSE)
    check(n >= 1 and tp.read_byml(Path(p3).read_bytes())["Life"] == tp.I(27), "moved back: %d\n%s" % (n, out))
    print("ok: with the list's order changed since the start nothing is rebuilt and the tab says the next start; moved "
          "back, it rebuilds")

    # readers on four threads through a hundred rebuilds
    va, vb = tmp / "a.json", tmp / "b.json"
    va.write_text(json.dumps(tp.patch(tp.op("set", "Name", "Octorak"), target=LOOSE), indent=1))
    vb.write_text(json.dumps(tp.patch(tp.op("set", "Name", "Octorek"), target=LOOSE), indent=1))
    t0 = time.time()
    lines = game.cmd("stress 100 %s %s %s %s Octorak Octorek %s %s %s" % (m / "01-life", life, va, vb, LOOSE, PA, WHOLE))
    got = [ln for ln in lines if ln.startswith("stress ")]
    check(got, "the stress said nothing:\n" + "\n".join(lines))
    f = got[0].split()
    check(f[1:3] == ["rebuilds", "100"] and int(f[4]) == 100 and int(f[6]) > 1000 and f[8] == "0" and f[-1] == "0",
          "the stress: %s" % got[0])
    game.close()
    print("ok: 4 readers, %s opens through 100 rebuilds (%.1f s): every one a whole file of one version, the old tables freed "
          "only once let go (at most %s kept at once)" % (f[6], time.time() - t0, f[-3]))


def rescan_checks(built, tmp):
    g = tmp / "game2"
    romfs, m = g / "romfs", g / "mods"
    arch.put(romfs / WHOLE, b"g" * 64)
    arch.put(romfs / arch.TABLE, arch.raw_frame(arch.restbl({WHOLE: 1000})))
    arch.put(m / "01-whole/romfs" / WHOLE, b"w" * 64)
    arch.put(m / "02-cheats/cheats/0123456789abcdef.txt", b"[x]\n04000000 00000000 00000000\n")
    arch.put(m / "03-code/exefs/a.ips", b"PATCH" + b"EOF")
    arch.write_list(g, [("01-whole", True), ("02-cheats", True), ("03-code", True)])
    exe = g / built.name
    shutil.copy2(built, exe)
    game = Game(exe, g, watch=True)
    check(game.cmd("restart") == ["restart 0"], "a restart asked at the start")
    shape0 = game.cmd("shape " + str(m))[0]
    check(game.cmd("shape " + str(m))[0] == shape0, "the mods folder's shape changed with nothing changing")

    # a mod staged under a '.' name: not listed; moved into place: listed, its file served from the next open
    staged = m / ".adding-1"
    arch.put(staged / "romfs" / WHOLE, b"N" * 64)
    out = "\n".join(game.cmd("changed 0 1"))
    check("04-new" not in out and ".adding" not in out and len(game.notes()) == 3, "a staged folder was listed:\n" + out)
    os.rename(staged, m / "04-new")
    out = "\n".join(game.cmd("changed 0 1"))
    notes = game.notes()
    served = game.open(WHOLE)
    check("04-new" in notes and "Found while the game runs, and loaded" in notes["04-new"] and
          Path(served.replace("\\", "/")).read_bytes() == b"N" * 64,
          "a mod moved in: %s\n%s\n%s" % (served, notes, out))
    check("log: mods: 04-new: found in the mods folder while the game runs: its files are served from their next load" in out,
          "the log's line:\n" + out)
    check(game.cmd("restart") == ["restart 0"], "a mod added and served asks for a restart")
    check(game.cmd("shape " + str(m))[0] != shape0, "the shape did not change with a mod added")
    print("ok: a mod staged under a '.' name is not listed; moved into place it is, and served from the next open")

    # removed: marked, and the game's own... here 01-whole's file again
    shutil.rmtree(m / "04-new")
    out = "\n".join(game.cmd("changed 0 1"))
    served = game.open(WHOLE)
    check(Path(served.replace("\\", "/")).read_bytes() == b"w" * 64 and
          "Removed from the mods folder while the game runs" in game.notes()["04-new"], "a mod removed: %s\n%s" % (served, out))
    print("ok: a mod removed is marked on its row, and its files are no longer served")

    # put back where it was (the launcher reinstalling a mod it removed): looked at again as a mod found now, on its own
    # row, and its files served from the next open
    arch.put(m / "04-new/romfs" / WHOLE, b"B" * 64)
    out = "\n".join(game.cmd("changed 0 1"))
    served = game.open(WHOLE)
    rows = [ln for ln in game.cmd("notes") if ln.startswith("mod 04-new: ")]
    check(len(rows) == 1 and "Removed from the mods folder" not in rows[0] and
          "Found while the game runs, and loaded" in rows[0] and Path(served.replace("\\", "/")).read_bytes() == b"B" * 64,
          "a mod put back where it was removed from: %s\n%s\n%s" % (served, rows, out))
    check(game.cmd("restart") == ["restart 0"], "a mod put back and served asks for a restart")
    print("ok: a mod put back where it was removed from is looked at again, on its own row, and served from the next open")

    # what a start makes: cheats, ExeFS code; undone, the note goes
    (m / "02-cheats/cheats/0123456789abcdef.txt").write_bytes(b"[y]\n04000000 00000000 00000001\n")
    touch_later(m / "02-cheats/cheats/0123456789abcdef.txt", 20)
    (m / "03-code/exefs/b.ips").write_bytes(b"PATCH" + b"EOF")
    out = "\n".join(game.cmd("changed 0 1"))
    notes = game.notes()
    check("Changed while the game runs: its cheats changed" in notes["02-cheats"] and
          "Changed while the game runs: its ExeFS code changed" in notes["03-code"] and game.cmd("restart") == ["restart 1"],
          "restart needed: %s\n%s" % (notes, out))
    (m / "03-code/exefs/b.ips").unlink()
    game.cmd("changed 0 1")
    check("Changed while the game runs" not in game.notes()["03-code"], "undone, 03-code's note stays")
    print("ok: a mod's cheats or ExeFS code changed say restart needed (the menu's question too); undone, the note goes")

    # mods.json: this run's own write changes nothing; another program's switches the mods
    game.cmd("move 2 2")   # (a move up: written now)
    out = "\n".join(game.cmd("changed 1 0"))
    check("switched" not in out, "this run's own write of mods.json switched mods:\n" + out)
    lst = json.loads((g / "mods.json").read_text())
    for e in lst["mods"]:
        if e["id"] == "local/01-whole":
            e["enabled"] = False
    (g / "mods.json").write_text(json.dumps(lst, indent=1))
    out = "\n".join(game.cmd("changed 1 0"))
    check("log: mods: 01-whole switched off in mods.json while the game runs (at the next start)" in out,
          "mods.json switched by another program:\n" + out)
    game.close()
    print("ok: mods.json changed by another program switches the mods as it says; this run's own write changes nothing")


def empty_checks(built, tmp):
    """a game started with no mod: the watch is all there is (nothing made); its first mod, found while it runs, is listed
    and its files are served from the next open"""
    g = tmp / "game3"
    romfs, m = g / "romfs", g / "mods"
    arch.put(romfs / WHOLE, b"g" * 64)
    arch.put(romfs / arch.TABLE, arch.raw_frame(arch.restbl({WHOLE: 1000})))
    m.mkdir(parents=True)
    exe = g / built.name
    shutil.copy2(built, exe)
    game = Game(exe, g, watch=True)
    made = [p for p in (g / "modcache").rglob("*")] if (g / "modcache").exists() else []
    check(not game.notes() and game.open(WHOLE) == "(the game's)" and not made, "an empty start made something: %s" % made)
    out = "\n".join(game.cmd("changed 0 1"))
    check(not game.notes(), "nothing in the mods folder, yet listed:\n" + out)
    arch.put(m / "01-first/romfs" / WHOLE, b"F" * 64)
    out = "\n".join(game.cmd("changed 0 1"))
    notes = game.notes()
    served = game.open(WHOLE)
    check("01-first" in notes and "Found while the game runs, and loaded" in notes["01-first"] and
          Path(served.replace("\\", "/")).read_bytes() == b"F" * 64, "the first mod: %s\n%s\n%s" % (served, notes, out))
    check(game.cmd("restart") == ["restart 0"], "the first mod, served, asks for a restart")
    game.close()
    print("ok: a game started with no mod watches only; its first mod found while it runs is listed and served from the next "
          "open")


def empty_system_checks(built, tmp):
    """the shipped default: no mod of the player's, and one "always" system mod (the Discord status: tests/modrt_stub.py's
    T_SYSTEM_MOD, told as the loader tells it). The start keeps places for the mods found later (systems_only), and the
    system mods' rows put in after must not take them back: a mod installed while the game runs is listed and served"""
    g = tmp / "game4"
    romfs, m = g / "romfs", g / "mods"
    arch.put(romfs / WHOLE, b"g" * 64)
    arch.put(romfs / arch.TABLE, arch.raw_frame(arch.restbl({WHOLE: 1000})))
    m.mkdir(parents=True)
    exe = g / built.name
    shutil.copy2(built, exe)
    game = Game(exe, g, watch=True, extra_env={"T_SYSTEM_MOD": "system/always 1 -"})
    check(list(game.notes()) == ["system/always"], "the start's rows: %s" % game.notes())
    arch.put(m / "01-first/romfs" / WHOLE, b"F" * 64)
    out = "\n".join(game.cmd("changed 0 1"))
    notes = game.notes()
    served = game.open(WHOLE)
    check("01-first" in notes and "Found while the game runs, and loaded" in notes["01-first"] and
          Path(served.replace("\\", "/")).read_bytes() == b"F" * 64,
          "with only an \"always\" system mod at the start, the first mod of the player's: %s\n%s\n%s" % (served, notes, out))
    game.close()
    print("ok: a game started with only an \"always\" system mod (the shipped default) lists its first mod found while it "
          "runs, and serves it from the next open")


def empty_trust_checks(built, tmp):
    """a game started with no mod of the player's (and one with only an "always" system mod) reads the trust file when its
    first mods come (hot_first_mods): a manifest mod found while it runs is told its unsafe grants from mods-trust.json, as
    at a start with it (the stub's T_MANIFEST mods, tests/modrt_stub.py)"""
    for name, extra in (("game5", {}), ("game6", {"T_SYSTEM_MOD": "system/always 1 -"})):
        g = tmp / name
        romfs, m = g / "romfs", g / "mods"
        arch.put(romfs / WHOLE, b"g" * 64)
        arch.put(romfs / arch.TABLE, arch.raw_frame(arch.restbl({WHOLE: 1000})))
        m.mkdir(parents=True)
        (g / "mods.json").write_text(json.dumps({"mods": [{"id": "t/nat", "enabled": True, "granted": ["storage"]}]}),
                                     encoding="utf-8")
        (g / "mods-trust.json").write_text(json.dumps({"mods": [{"id": "t/nat", "granted": ["memory.write"]}]}),
                                           encoding="utf-8")
        exe = g / built.name
        shutil.copy2(built, exe)
        game = Game(exe, g, watch=True, extra_env=dict(extra, T_MANIFEST="1"))
        (m / "nat").mkdir()
        (m / "nat" / "mod.json").write_text("{}")
        out = game.cmd("changed 0 1")
        listed = [ln for ln in out if ln.startswith("listed t/nat ")]
        check(listed and json.loads(listed[-1].split(" ", 2)[2]) == ["storage", "memory.write"],
              "%s: the first mod found while the game runs is not told the trust file's grants: %r\n%s"
              % (name, listed, "\n".join(out)))
        game.close()
    print("ok: a game started with no mod of the player's reads the trust file for the first mods found while it runs")


def reader_checks():
    """the readers outside nn_fs.c count themselves the same way: the texture packs' upscale thread starts after
    romfs_counted (a thread started before it would leave a count it never entered) and reaches the layers only through
    hos_romfs_resolve, never a hold of its own"""
    mods = (ROOT / "host" / "mods.c").read_text(encoding="utf-8")
    init = mods[mods.index("void hos_mods_init(const char *image_path) {"):]
    counted, packs = init.find("romfs_counted();"), init.find("hos_texture_packs_start(")
    check(0 <= counted < packs, "hos_mods_init: romfs_counted must come before hos_texture_packs_start (its upscale thread)")
    packs_c = (ROOT / "host" / "texture_packs.c").read_text(encoding="utf-8")
    check("hos_romfs_resolve(" in packs_c and "romfs_hold" not in packs_c and "romfs_build_" not in packs_c,
          "host/texture_packs.c reaches the layers only through hos_romfs_resolve")
    print("ok: the upscale thread starts after romfs_counted and resolves through hos_romfs_resolve alone")


def asan_flags(cc, tmp):
    """AddressSanitizer's flags when cc builds and runs with them, else none"""
    probe = tmp / "probe.c"
    probe.write_text("int main(void) { return 0; }\n")
    flags = ["-fsanitize=address", "-fno-omit-frame-pointer", "-g"]
    try:
        subprocess.run([cc, *flags, str(probe), "-o", str(tmp / "probe")], check=True, capture_output=True)
        subprocess.run([str(tmp / "probe")], check=True, capture_output=True)
    except (OSError, subprocess.CalledProcessError):
        return []
    return flags


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if sys.platform == "darwin":
        print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
        return
    reader_checks()
    with tempfile.TemporaryDirectory(prefix="mods-hot-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture").mkdir()
        built = tmp / "fixture" / ("longshot.exe" if WINDOWS else "longshot")
        extra = asan_flags(a.cc, tmp) + ([] if WINDOWS else ["-pthread"])
        arch.build_mods(a.cc, tmp / "fixture", built, main=MAIN, extra=extra)
        print("built%s" % (" with AddressSanitizer" if extra[:1] == ["-fsanitize=address"] else ""))
        hot_checks(built, tmp)
        rescan_checks(built, tmp)
        empty_checks(built, tmp)
        empty_system_checks(built, tmp)
        empty_trust_checks(built, tmp)
    print("PASS: hot reload's rebuild of the files a start serves, and the rescan of the mods folder, while the game runs")


if __name__ == "__main__":
    main()
