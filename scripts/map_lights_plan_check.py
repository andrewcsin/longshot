"""Runs the map-lights feed's planner (host/map_lights.c and what it plans with) over the game's own files, to see that what it makes is well formed:
the maps folder's scene files are planned against the game's romfs folder (read only), every file the plan makes is built as the file layer would build it
(into a temporary folder that is deleted at the end), read again with the host's BYML reader, and the palette pack is read and written again unchanged
to see that the archive's layout is the game's. Nothing is written anywhere else and no game runs.

    python -I scripts/map_lights_plan_check.py <romfs folder> <maps folder> [--cc clang] [--cxx clang++]

It skips (exit 0, one line) when the romfs folder is not there. Its output names the game's files and identifiers: keep it local.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"
ZSTD = ROOT / "third_party" / "zstd" / "lib"
ZSTD_FILES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
              "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c",
              "decompress/zstd_decompress_block.c"]

HARNESS = r'''
#include "map_lights.c"   /* (the feed's host side, its state in reach) */
#include "oot_banc.h"
#include "oot_byml.h"
#include <stdarg.h>
const char *hos_romfs_dir;
const char *hos_maps_dir(void) { return getenv("ML_MAPS"); }
int hos_mods_romfs(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
int hos_mods_file(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("LOG "); vprintf(fmt, ap); printf("\n"); va_end(ap); }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    hos_romfs_dir = argv[1];
    hos_map_lights_init();
    printf("ON %d, %zu files planned\n", hos_map_lights_on, nserved);
    int bad = 0;
    for (size_t i = 0; i < nserved; i++) {
        const MlFile *f = served[i].file;
        char path[1024];
        if (!hos_map_lights_romfs(f->rel, path, sizeof path)) { printf("NOT SERVED %s\n", f->rel); bad++; continue; }
        int ok = 1;
        if (!f->zs && strstr(f->rel, ".bgyml")) {
            Byml b;
            ok = byml_open(&b, f->data, f->n) && byml_count(&b, byml_root(&b)) > 0;
        }
        printf("%s %-110s %8zu bytes (was %zu), entry %u, %s\n", ok ? "ok " : "BAD", f->rel, f->n, f->old_n, f->entry, f->what);
        bad += !ok;
    }
    /* the table, through the file layer */
    if (nserved) {
        char path[1024];
        int ok = hos_map_lights_romfs("System/Resource/ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs", path, sizeof path);
        printf("%s the size table is served%s\n", ok ? "ok " : "BAD", ok ? "" : ": see the log");
        bad += !ok;
    }
    /* the pack read and written again unchanged */
    size_t n;
    uint8_t *d = src_unzs(NULL, "Pack/EnvPalette.pack.zs", "pack.zsdic", &n);
    if (d) {
        MlSarcFile *files;
        size_t count, k;
        uint8_t *again = ml_sarc_read(d, n, &files, &count) ? ml_sarc_write(files, count, &k) : NULL;
        const int same = again && k == n && !memcmp(again, d, n);
        printf("%s the palette pack, %zu files, written again from what was read is %s (%zu and %zu bytes)\n", same ? "ok " : "-- ", count, same ? "the same bytes" : "not the same bytes", n, again ? k : 0);
    } else puts("-- the palette pack could not be read");
    printf("%d problems\n", bad);
    return bad != 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("romfs")
    ap.add_argument("maps")
    ap.add_argument("--cc", default=None)
    ap.add_argument("--cxx", default=None)
    a = ap.parse_args()
    romfs = Path(a.romfs)
    if not (romfs / "System" / "GameGraphics").is_dir():
        print("skipped: no game files at %s" % romfs)
        return 0
    mingw = os.environ.get("LONGSHOT_MINGW")
    find = lambda want, names: want or next((n for n in ([os.path.join(mingw, "bin", names[0])] if mingw else []) + names if shutil.which(n)), None)
    cc, cxx = find(a.cc, ["clang", "gcc", "cc"]), find(a.cxx, ["clang++", "g++", "c++"])
    if not cc or not cxx:
        print("skipped: no C and C++ compiler")
        return 0
    with tempfile.TemporaryDirectory(prefix="map-lights-plan-check-") as d:
        tmp = Path(d).resolve()
        objs = []
        for z in ZSTD_FILES:
            o = tmp / (Path(z).stem + ".o")
            if subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(ZSTD), str(ZSTD / z), "-o", str(o)]).returncode:
                return 1
            objs.append(str(o))
        jo = tmp / "json.o"
        if subprocess.run([cxx, "-c", "-std=c++20", "-O1", "-w", "-I", str(HOST), str(HOST / "map_lights_json.cpp"), "-o", str(jo)]).returncode:
            return 1
        (tmp / "h.c").write_text(HARNESS, encoding="utf-8")
        exe_dir = tmp / "host"
        exe_dir.mkdir()
        exe = exe_dir / ("h.exe" if os.name == "nt" else "h")
        srcs = [HOST / n for n in ("map_lights_build.c", "map_lights_ambient.c", "map_lights_files.c", "oot_byml_write.c", "oot_byml.c", "oot_romfs.c", "oot_heart_containers.c", "oot_banc.c", "oot_model.c")]
        cmd = [cc, "-std=c11", "-O1", "-w", "-D_GNU_SOURCE", "-DHEART_CONTAINERS_NO_GAME", "-I", str(HOST), "-I", str(ZSTD), str(tmp / "h.c")] + [str(s) for s in srcs] + objs + [str(jo), "-lm"]
        cmd += ["-lc++", "-lunwind"] if os.name == "nt" else ["-lstdc++"]
        r = subprocess.run(cmd + ["-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            print(r.stderr)
            return 1
        env = dict(os.environ, ML_MAPS=str(Path(a.maps).resolve()))
        r = subprocess.run([str(exe), str(romfs)], capture_output=True, text=True, env=env)
        print(r.stdout, end="")
        if r.stderr:
            print(r.stderr, end="")
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
