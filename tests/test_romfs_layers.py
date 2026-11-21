"""Game-free: the RomFS as layers (host/romfs_layers.c, Modding API spec 6.1's first piece). The game's own RomFS is layer 0
and never indexed; each mod that is on is a layer above it in the list's order, and a path several layers have is served the
last layer's copy whole. host/romfs_layers.c as it is, with made-up host paths (no game data), checks:

- no layer: nothing is served, every open is the game's own (the button prompts and the texts are still asked, as before);
- last layer wins, every copy kept under it in the layers' order, and the layer whose file is taken named once per add;
- one layer's second spelling of a path replaces its first (no layer taken); a folder and a file of one path keep only the
  last layer's;
- a made file (modcache/) is served in the copies' place; a game file made over (no copy) is served too, and not listed as
  an extra entry of its folder;
- a path served whatever the layers have: whole (the size table made from the final files) or with the prompts asked;
- a folder's listing: the entries only the layers have, one level deep, with the name as the mod spells it;
- the Mods tab's move (romfs_swap) renumbers the copies;
- a path's first open is logged once when several threads open it at once (the game's threads and content.read's reader
  resolve the same files): its log line is claimed before it is written, by one of them.

python -I -B tests/test_romfs_layers.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == "nt"

HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n")

MAIN = r'''#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "romfs_layers.h"
static volatile int racing;
static volatile LONG race_logs;
void hos_log(const char *f, ...) {
    if (racing) {   /* (a slow log: every other thread opens the path while the first one's line is written) */
        InterlockedIncrement(&race_logs);
        Sleep(200);
        return;
    }
    va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap);
}
static volatile LONG race_go;
static DWORD WINAPI race_open(LPVOID arg) {
    char out[256];
    while (!race_go) Sleep(0);
    *(int *)arg = hos_romfs_resolve("UI/Race.zs", out, sizeof out) && !strcmp(out, "/m1/romfs/UI/Race.zs");
    return 0;
}
static int prompts_asked, texts_asked;
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) {
    prompts_asked++;
    if (strstr(key, ".rsizetable.zs") && mod) { snprintf(out, cap, "%s+prompts", mod); return 1; }
    return 0;
}
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; texts_asked++; return 0; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
static int listed;
static char names[8][64];
static void extra(void *arg, const char *name, int is_dir, uint64_t size) {
    (void)arg, (void)is_dir, (void)size;
    if (listed < 8) snprintf(names[listed], sizeof names[listed], "%s", name);
    listed++;
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *game = argv[1];   /* (a folder standing for the game's: dir_extras looks there) */
    char out[1024], key[256], h[1024];
    /* no layer: the game's own, the prompts and the texts asked */
    CHECK(!hos_romfs_resolve("UI/A.zs", out, sizeof out) && prompts_asked == 1 && texts_asked == 1);
    CHECK(!hos_romfs_file("UI/A.zs", out, sizeof out) && romfs_count() == 0);
    romfs_key("UI\\Sub/A.ZS", key, sizeof key);
    CHECK(!strcmp(key, "ui/sub/a.zs"));
    /* three layers of one file: the last wins, every copy kept, each add names the layer taken */
    CHECK(romfs_add("ui/a.zs", "/m0/romfs/UI/A.zs", "UI/A.zs", 10, 1, 0, 0) == -1);
    CHECK(romfs_add("ui/a.zs", "/m1/romfs/UI/A.zs", "UI/A.zs", 20, 2, 0, 1) == 0);
    CHECK(romfs_add("ui/a.zs", "/m2/romfs/ui/a.zs", "ui/a.zs", 30, 3, 0, 2) == 1);
    RomfsPath *p = romfs_find("ui/a.zs");
    CHECK(p && p->ncopies == 3 && p->copies[0].layer == 0 && p->copies[1].layer == 1 && romfs_top(p)->layer == 2);
    CHECK(!strcmp(p->rel, "ui/a.zs") && romfs_top(p)->size == 30 && romfs_top(p)->mtime == 3);
    CHECK(hos_romfs_resolve("UI/A.zs", out, sizeof out) && !strcmp(out, "/m2/romfs/ui/a.zs"));
    CHECK(hos_romfs_file("ui/A.zs", out, sizeof out) && !strcmp(out, "/m2/romfs/ui/a.zs"));
    /* a layer's second spelling replaces its first: nothing taken */
    CHECK(romfs_add("ui/b.zs", "/m1/romfs/UI/B.zs", "UI/B.zs", 1, 0, 0, 1) == -1);
    CHECK(romfs_add("ui/b.zs", "/m1/romfs/ui/b.zs", "ui/b.zs", 2, 0, 0, 1) == -1);
    p = romfs_find("ui/b.zs");
    CHECK(p->ncopies == 1 && !strcmp(romfs_top(p)->host, "/m1/romfs/ui/b.zs"));
    /* a folder and a file of one path: the last layer's alone */
    CHECK(romfs_add("ui/c", "/m0/romfs/UI/C", "UI/C", 0, 0, 1, 0) == -1);
    CHECK(romfs_add("ui/c", "/m1/romfs/UI/C", "UI/C", 5, 0, 0, 1) == -1);
    p = romfs_find("ui/c");
    CHECK(p->ncopies == 1 && !p->is_dir && romfs_top(p)->layer == 1);
    CHECK(romfs_add("ui/sub", "/m1/romfs/UI/Sub", "UI/Sub", 0, 0, 1, 1) == -1);
    CHECK(romfs_add("ui/sub/new.bin", "/m1/romfs/UI/Sub/New.bin", "UI/Sub/New.bin", 7, 0, 0, 1) == -1);
    /* a made file is served in the copies' place */
    romfs_made(romfs_find("ui/a.zs"), "/cache/archives/1-A.zs");
    CHECK(hos_romfs_resolve("UI/A.zs", out, sizeof out) && !strcmp(out, "/cache/archives/1-A.zs"));
    /* a game file made over: served, not listed as an extra */
    p = romfs_path("ui/game.bgyml", "UI/Game.bgyml");
    CHECK(p && p->ncopies == 0 && !strcmp(p->rel, "UI/Game.bgyml"));
    CHECK(!hos_romfs_resolve("UI/Game.bgyml", out, sizeof out));   /* (nothing made yet: the game's) */
    romfs_made(p, "/cache/files/2-Game.bgyml");
    CHECK(hos_romfs_resolve("UI/Game.bgyml", out, sizeof out) && !strcmp(out, "/cache/files/2-Game.bgyml"));
    /* served whatever the layers have: with the prompts asked, then whole */
    romfs_add("system/resource/t.rsizetable.zs", "/m0/romfs/t.zs", "System/Resource/T.rsizetable.zs", 1, 0, 0, 0);
    romfs_serve("system/resource/t.rsizetable.zs", "/m1/own.zs", 0);
    CHECK(hos_romfs_resolve("System/Resource/T.rsizetable.zs", out, sizeof out) && !strcmp(out, "/m1/own.zs+prompts"));
    CHECK(hos_romfs_file("System/Resource/T.rsizetable.zs", out, sizeof out) && !strcmp(out, "/m1/own.zs"));
    romfs_serve("system/resource/t.rsizetable.zs", "/cache/rsizetable.zs", 1);
    CHECK(hos_romfs_resolve("System/Resource/T.rsizetable.zs", out, sizeof out) && !strcmp(out, "/cache/rsizetable.zs"));
    CHECK(!hos_romfs_file("System/Resource/T.rsizetable.zs", out, sizeof out));   /* (whole: the prompts do not merge theirs) */
    /* a folder's listing: entries only the layers have, one deep, as the mod spells them */
    snprintf(h, sizeof h, "%s/UI", game);
    listed = 0;
    CHECK(hos_romfs_dir_extras("UI", h, extra, NULL) == 3 && listed == 3);   /* (a.zs is the game's too; b.zs, C, Sub: not) */
    int b = 0, c = 0, sub = 0;
    for (int i = 0; i < 3; i++) b += !strcmp(names[i], "b.zs"), c += !strcmp(names[i], "C"), sub += !strcmp(names[i], "Sub");
    CHECK(b == 1 && c == 1 && sub == 1);
    listed = 0;
    CHECK(hos_romfs_dir_extras("ui/sub/", "<", extra, NULL) == 1 && !strcmp(names[0], "New.bin"));
    /* the Mods tab's move: the copies' layers follow */
    romfs_swap(0, 2);
    p = romfs_find("ui/a.zs");
    CHECK(p->copies[0].layer == 2 && p->copies[2].layer == 0 && romfs_top(romfs_find("ui/b.zs"))->layer == 1);
    size_t n = 0;
    for (size_t i = 0; i < romfs_slots(); i++) n += romfs_slot(i) != NULL;
    CHECK(n == romfs_count() && n == 7);
    /* eight threads open one path at once: its first open logged by one of them */
    CHECK(romfs_add("ui/race.zs", "/m1/romfs/UI/Race.zs", "UI/Race.zs", 1, 0, 0, 1) == -1);
    racing = 1;
    HANDLE th[8];
    int ok[8] = {0};
    for (int i = 0; i < 8; i++) CHECK((th[i] = CreateThread(NULL, 0, race_open, &ok[i], 0, NULL)) != NULL);
    race_go = 1;
    for (int i = 0; i < 8; i++) WaitForSingleObject(th[i], INFINITE), CloseHandle(th[i]);
    racing = 0;
    for (int i = 0; i < 8; i++) CHECK(ok[i]);
    if (race_logs != 1) fprintf(stderr, "FAIL: a path opened by 8 threads at once was logged %d times, not once\n", (int)race_logs);
    CHECK(race_logs == 1);
    printf("PASS: the RomFS as layers\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="romfs-layers-") as tmp:
        tmp = Path(tmp)
        src = tmp / "src"
        src.mkdir()
        (src / "romfs_layers.c").write_bytes((ROOT / "host/romfs_layers.c").read_bytes())
        (src / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "main.c").write_text(MAIN, encoding="utf-8")
        game = tmp / "game"
        (game / "UI").mkdir(parents=True)
        (game / "UI" / "a.zs").write_bytes(b"game")   # (the game's own, as the top layer spells it: not an extra entry)
        exe = tmp / ("layers.exe" if WINDOWS else "layers")
        cmd = [a.cc, "-std=gnu11", "-Wall", "-Wextra", "-I", str(ROOT / "host"), str(src / "romfs_layers.c"), str(tmp / "main.c")]
        if not WINDOWS:   # (the Win32 calls on POSIX, as tests/test_mods_list.py builds them)
            cmd[2:2] = ["-D_GNU_SOURCE", "-I", str(ROOT / "host/posix")]
            cmd += [str(ROOT / "host/posix/win32_posix.c"), "-lpthread", "-ldl"]
        subprocess.run(cmd + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe), str(game)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_romfs_layers: failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
