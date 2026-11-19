"""The self-check of host/oot_model_mesh.c against the game's own model files. A LOCAL script: it needs the game's unpacked RomFS folder,
reads it and never writes to it, and prints counts only (no name of a game file, no game data). Nothing it makes leaves the PC.

    python -I scripts/model_mesh_check.py <romfs folder> [--cc clang] [--limit N]

For every shape of every model file it loads the level 0 mesh and checks: the bounds of the positions as stored against the shape's own box
(host/oot_model.c's, the facts reader), every index in range, the share of degenerate triangles; it loads every other level of detail too, makes
the connected pieces, and times the loads. It prints the models and shapes read, the shapes that match, the worst mismatch (by class: not skinned,
one influence, several), the position formats met, the shapes refused and why, the piece counts, the timings and the memory.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"
ZSTD = ROOT / "third_party" / "zstd" / "lib"
ZSTD_FILES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
              "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c",
              "decompress/zstd_decompress_block.c"]

HARNESS = r"""
#include "oot_model_mesh.h"
#include "oot_romfs.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

const char *hos_romfs_dir;
int hos_mods_romfs(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
void hos_log(const char *fmt, ...) { (void)fmt; }

static double now(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
static int cmp_d(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

typedef struct { long shapes, match, mismatch, slack_n, slack_big; double worst, worst_rel, slack_max; } Class;
static Class mlcls[3];
static long ml_ok, ml_rel[5], ml_tab[2];
static Class cls[3];   /* by influences: 0 not skinned, 1 rigid, 2 several */
static const char *cname[3] = {"not skinned", "one influence", "several influences"};

#define MAXF 32
static struct { unsigned code; long n; } fmts[MAXF];
static struct { char why[96]; long n; } refused[64];
static int nrefused;
static long models, models_with_shapes, nomodel, shapes, meshlets, lodmeshes, lod_ok, lod_bad_range, tris_total, tris_degenerate, shapes_degenerate;
static long contained_bad, contained_n;
static long pc[2][4], pmax[2];   /* pieces: [all, emission][1, 2..10, more, total] */
static long pieces_total;
static double *times, *times_land, *bytes_all;
static long ntimes, ntimes_land, nbytes;
static long reads_ok;

static void note_format(unsigned c) {
    for (int i = 0; i < MAXF; i++) {
        if (fmts[i].n && fmts[i].code != c) continue;
        fmts[i].code = c, fmts[i].n++;
        return;
    }
}
static void note_refusal(const char *why) {
    char key[96];
    snprintf(key, sizeof key, "%s", why);
    for (char *p = key; *p; p++)   /* (the numbers out: one line for each kind of reason) */
        if (*p >= '0' && *p <= '9') { char *q = p; while (*q >= '0' && *q <= '9') q++; memmove(p + 1, q, strlen(q) + 1); *p = '#'; }
    for (int i = 0; i < nrefused; i++)
        if (!strcmp(refused[i].why, key)) { refused[i].n++; return; }
    if (nrefused < 64) snprintf(refused[nrefused].why, sizeof refused[0].why, "%s", key), refused[nrefused++].n = 1;
}

static int emission_material(const ModelFile *m, int mat) {
    const ModelMaterial *t = model_material(m, mat);
    return t && (t->emission_samplers > 0 || t->emission_option > 0);
}

static void bucket(long b[4], long *max, int n) {
    b[n == 1 ? 0 : n <= 10 ? 1 : 2]++, b[3]++;
    if (n > *max) *max = n;
}

static void check_shape(const uint8_t *d, size_t n, const ModelFile *m, int si, int land) {
    const ModelShape *s = model_shape(m, si);
    char why[200];
    shapes++;
    const int ml = (s->flags & MODEL_SHAPE_MESHLETS) != 0;
    meshlets += ml;
    ModelMesh mesh;
    const double t0 = now();
    const int ok = model_mesh_from_bytes(d, n, m, si, 0, &mesh, why, sizeof why);
    const double dt = now() - t0;
    if (!ok) { note_refusal(why); return; }
    reads_ok++;
    ml_ok += ml;
    note_format(mesh.format);
    if (ntimes % 1 == 0) {
        times[ntimes++] = dt;
        if (land) times_land[ntimes_land++] = dt;
        bytes_all[nbytes++] = (double)mesh.bytes;
    }
    tris_total += mesh.tri_count;
    long degenerate = 0;
    for (uint32_t t = 0; t < mesh.tri_count; t++) {
        const uint32_t a = mesh.tri[3 * t], b = mesh.tri[3 * t + 1], c = mesh.tri[3 * t + 2];
        if (a >= mesh.vertex_count || b >= mesh.vertex_count || c >= mesh.vertex_count) { lod_bad_range++; continue; }
        if (a == b || b == c || a == c) { degenerate++; continue; }
        const float *p = mesh.pos + 3 * (size_t)a, *q = mesh.pos + 3 * (size_t)b, *r = mesh.pos + 3 * (size_t)c;
        const double e1[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]}, e2[3] = {r[0] - p[0], r[1] - p[1], r[2] - p[2]};
        const double cx = e1[1] * e2[2] - e1[2] * e2[1], cy = e1[2] * e2[0] - e1[0] * e2[2], cz = e1[0] * e2[1] - e1[1] * e2[0];
        if (0.5 * sqrt(cx * cx + cy * cy + cz * cz) < 1e-9) degenerate++;
    }
    tris_degenerate += degenerate;
    if (mesh.tri_count && degenerate * 100 > (long)mesh.tri_count) shapes_degenerate++;
    /* the shape's own box against the bounds of the positions as stored; half floats carry 11 bits, so the tolerance is the size of one step at the largest coordinate */
    const int k = s->influences == 0 ? 0 : s->influences == 1 ? 1 : 2;
    if (ml && s->has_box) {   /* a meshlet shape: the positions are steps of 0.0005 from the buffer's origin, and the stored box may be larger than the geometry */
        double big = 0, outside = 0, slack = 0;
        for (int a = 0; a < 3; a++) {
            const double lo = (double)s->box.center[a] - s->box.extent[a], hi = (double)s->box.center[a] + s->box.extent[a];
            big = fmax(big, fmax(fabs(lo), fabs(hi)));
            outside = fmax(outside, fmax(lo - mesh.local_min[a], mesh.local_max[a] - hi));   /* (the geometry beyond the box) */
            slack = fmax(slack, fmax(mesh.local_min[a] - lo, hi - mesh.local_max[a]));      /* (the box beyond the geometry) */
        }
        const double tol = 1.5e-3 + 2e-6 * big;
        mlcls[k].shapes++;
        if (outside > tol) mlcls[k].mismatch++;   /* (the geometry outside the box: wrong) */
        else if (slack <= tol) mlcls[k].match++;
        else { mlcls[k].slack_n++; if (slack > mlcls[k].slack_max) mlcls[k].slack_max = slack; if (slack > 0.05) mlcls[k].slack_big++; }
        if (outside > mlcls[k].worst) mlcls[k].worst = outside;
        {   /* the slack against the box's own size, and the triangle count against the shape's own table of them (the record at the shape's +0x18, +0x20) */
            const double side = fmax(2 * s->box.extent[0], fmax(2 * s->box.extent[1], 2 * s->box.extent[2])), rel = side > 0 ? slack / side : 0;
            ml_rel[rel <= 1.5e-3 / (side > 0 ? side : 1) ? 0 : rel <= 0.001 ? 1 : rel <= 0.01 ? 2 : rel <= 0.1 ? 3 : 4]++;
            const uint64_t shapes_at = (uint64_t)d[0x28] | (uint64_t)d[0x29] << 8 | (uint64_t)d[0x2A] << 16 | (uint64_t)d[0x2B] << 24;
            const uint64_t fm = shapes_at, sh = (uint64_t)d[fm + 0x28] | (uint64_t)d[fm + 0x29] << 8 | (uint64_t)d[fm + 0x2A] << 16 | (uint64_t)d[fm + 0x2B] << 24;
            const uint64_t rec_p = sh + 0x60 * (uint64_t)si + 0x18, rec = (uint64_t)d[rec_p] | (uint64_t)d[rec_p + 1] << 8 | (uint64_t)d[rec_p + 2] << 16 | (uint64_t)d[rec_p + 3] << 24;
            const uint64_t tab = (uint64_t)d[rec + 0x20] | (uint64_t)d[rec + 0x21] << 8 | (uint64_t)d[rec + 0x22] << 16 | (uint64_t)d[rec + 0x23] << 24;
            const uint32_t want = (uint32_t)d[tab] | (uint32_t)d[tab + 1] << 8 | (uint32_t)d[tab + 2] << 16 | (uint32_t)d[tab + 3] << 24;
            ml_tab[mesh.tri_count == want]++;
        }
    } else if (s->has_box) {
        double err = 0, big = 0;
        for (int a = 0; a < 3; a++) {
            const double lo = (double)s->box.center[a] - s->box.extent[a], hi = (double)s->box.center[a] + s->box.extent[a];
            const double e = fmax(fabs(mesh.local_min[a] - lo), fabs(mesh.local_max[a] - hi));
            if (e > err) err = e;
            big = fmax(big, fmax(fabs(lo), fabs(hi)));
        }
        const double tol = (mesh.format == 0x1805 ? 2e-5 : 1.2e-3) * big + 1e-4;
        cls[k].shapes++;
        if (err <= tol) cls[k].match++;
        else cls[k].mismatch++;
        if (err > cls[k].worst) cls[k].worst = err;
        if (err / tol > cls[k].worst_rel) cls[k].worst_rel = err / tol;
        /* (placed in the model's space, the mesh lies inside its box placed by the same bone: the box's corners moved, which is the whole of it for a bone that only turns by right angles) */
        if (k == 0 && mesh.tri_count) {
            const ModelBone *b = model_bone(m, s->bone);
            contained_n++;
            if (b) {
                double ok2 = 1;
                for (int a = 0; a < 3; a++) {
                    const float *w = b->world;
                    const double c = w[4 * a] * s->box.center[0] + w[4 * a + 1] * s->box.center[1] + w[4 * a + 2] * s->box.center[2] + w[4 * a + 3];
                    const double e = fabs(w[4 * a]) * s->box.extent[0] + fabs(w[4 * a + 1]) * s->box.extent[1] + fabs(w[4 * a + 2]) * s->box.extent[2];
                    if (mesh.bmin[a] < c - e - tol * 2 - 1e-3 || mesh.bmax[a] > c + e + tol * 2 + 1e-3) ok2 = 0;
                }
                if (!ok2) contained_bad++;
            }
        }
    }
    /* the connected pieces of the level 0 mesh */
    ModelPieces pieces;
    if (model_mesh_pieces(&mesh, &pieces)) {
        bucket(pc[0], &pmax[0], pieces.count);
        pieces_total += pieces.count;
        if (emission_material(m, s->material)) bucket(pc[1], &pmax[1], pieces.count);
        model_pieces_free(&pieces);
    }
    model_mesh_free(&mesh);
    /* the other levels of detail: they load, their indices are in range */
    for (int l = 1; l < s->lod_count; l++) {
        ModelMesh lm;
        lodmeshes++;
        if (model_mesh_from_bytes(d, n, m, si, l, &lm, why, sizeof why) && lm.lod == l) {
            lod_ok++;
            for (uint32_t i = 0; i < lm.tri_count * 3; i++)
                if (lm.tri[i] >= lm.vertex_count) { lod_bad_range++; break; }
        } else note_refusal(why[0] ? why : "a level came back as another one");
        model_mesh_free(&lm);
    }
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    hos_romfs_dir = argv[1];
    FILE *list = fopen(argv[2], "r");
    if (!list) return 2;
    times = malloc(sizeof(double) * 40000), times_land = malloc(sizeof(double) * 40000), bytes_all = malloc(sizeof(double) * 40000);
    struct ZSTD_DDict_s *dd = romfs_dict("zs.zsdic");
    if (!dd) { puts("no dictionary"); return 1; }
    const double start = now();
    char line[512];
    while (fgets(line, sizeof line, list)) {
        line[strcspn(line, "\r\n")] = 0;
        char rel[600];
        snprintf(rel, sizeof rel, "Model/%s", line);
        size_t fn = 0, n = 0;
        uint8_t *file = romfs_read(rel, &fn);
        uint8_t *d = file ? romfs_unzstd(file, fn, dd, &n) : NULL;
        free(file);
        char why[200];
        ModelFile *m = d ? model_load_bytes(d, n, why, sizeof why) : NULL;
        if (!m) { nomodel++; free(d); continue; }
        models++;
        const int land = !strncmp(line, "Land_", 5) || !strncmp(line, "Obj_", 4);
        if (model_shape_count(m)) models_with_shapes++;
        for (int i = 0; i < model_shape_count(m); i++) check_shape(d, n, m, i, land);
        model_free(m);
        free(d);
    }
    printf("files listed that are no model (animations, no model, unreadable): %ld\n", nomodel);
    printf("models read: %ld (with shapes: %ld), shapes: %ld, meshlet shapes: %ld, shapes whose level 0 mesh was read: %ld\n", models, models_with_shapes, shapes, meshlets, reads_ok);
    for (int k = 0; k < 3; k++) {
        printf("class %-18s shapes with a box %ld, bounds match %ld, mismatch %ld, worst error %.5f (%.2f of the tolerance)\n", cname[k], cls[k].shapes, cls[k].match, cls[k].mismatch, cls[k].worst, cls[k].worst_rel);
    }
    for (int k = 0; k < 3; k++)
        printf("meshlet class %-18s shapes %ld: box equals the decoded bounds %ld, box larger than the geometry %ld (largest slack %.4f, over 5 cm: %ld), geometry outside the box %ld (worst %.5f)\n", cname[k], mlcls[k].shapes, mlcls[k].match, mlcls[k].slack_n, mlcls[k].slack_max, mlcls[k].slack_big, mlcls[k].mismatch, mlcls[k].worst);
    printf("meshlet shapes: %ld, decoded %ld; box slack against the box's size: within one step %ld, up to 0.1%% %ld, up to 1%% %ld, up to 10%% %ld, more %ld; triangle count equals the shape's own table: %ld of %ld\n", meshlets, ml_ok, ml_rel[0], ml_rel[1], ml_rel[2], ml_rel[3], ml_rel[4], ml_tab[1], ml_tab[0] + ml_tab[1]);
    printf("not skinned shapes whose mesh in the model's space lies inside the box moved by its bone: %ld of %ld\n", contained_n - contained_bad, contained_n);
    printf("position formats met (shapes):");
    for (int i = 0; i < MAXF && fmts[i].n; i++) printf(" 0x%04x %s=%ld", fmts[i].code, model_mesh_format_name(fmts[i].code), fmts[i].n);
    printf("\nprimitive types met: only triangle lists (3) are read; any other is a refusal that names it\n");
    printf("level of detail meshes beyond 0: read %ld of %ld, indices out of range: %ld\n", lod_ok, lodmeshes, lod_bad_range);
    printf("triangles in level 0 meshes: %ld, degenerate: %ld (%.4f%%), shapes with more than 1%% degenerate: %ld\n", tris_total, tris_degenerate, tris_total ? 100.0 * tris_degenerate / tris_total : 0.0, shapes_degenerate);
    printf("refusals (%d kinds):\n", nrefused);
    for (int i = 0; i < nrefused; i++) printf("  %ld x %s\n", refused[i].n, refused[i].why);
    const char *pn[2] = {"all shapes", "shapes whose material has emission facts"};
    for (int c = 0; c < 2; c++) printf("pieces, %s: %ld shapes: one piece %ld, 2 to 10 %ld, more than 10 %ld, most pieces in one shape %ld\n", pn[c], pc[c][3], pc[c][0], pc[c][1], pc[c][2], pmax[c]);
    printf("pieces in all: %ld\n", pieces_total);
    qsort(times, (size_t)ntimes, sizeof(double), cmp_d);
    qsort(times_land, (size_t)ntimes_land, sizeof(double), cmp_d);
    qsort(bytes_all, (size_t)nbytes, sizeof(double), cmp_d);
    if (ntimes) printf("time to read one shape's level 0 mesh (file already open): all %ld shapes median %.1f us, 99th %.1f us, worst %.1f us\n", ntimes, times[ntimes / 2] * 1e6, times[ntimes * 99 / 100] * 1e6, times[ntimes - 1] * 1e6);
    if (ntimes_land) printf("  buildings and props (Land_, Obj_): %ld shapes median %.1f us, worst %.1f us\n", ntimes_land, times_land[ntimes_land / 2] * 1e6, times_land[ntimes_land - 1] * 1e6);
    if (nbytes) printf("memory of one mesh: median %.0f bytes, 99th %.0f, largest %.0f\n", bytes_all[nbytes / 2], bytes_all[nbytes * 99 / 100], bytes_all[nbytes - 1]);
    /* one whole load from the file layer (decompress, facts, mesh) for a few hundred shapes of buildings and props */
    rewind(list);
    double whole[400];
    int nw = 0;
    while (nw < 400 && fgets(line, sizeof line, list)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "Land_", 5) && strncmp(line, "Obj_", 4)) continue;
        char *dot = strchr(line, '.');
        if (!dot) continue;
        char *end = strstr(dot + 1, ".bfres.zs");
        if (!end) continue;
        *dot = 0, *end = 0;
        ModelMesh mm;
        char why[200];
        const double t0 = now();
        if (model_mesh_load(line, dot + 1, 0, 0, &mm, why, sizeof why)) {
            whole[nw++] = now() - t0;
            model_mesh_free(&mm);
        }
    }
    qsort(whole, (size_t)nw, sizeof(double), cmp_d);
    if (nw) printf("whole load from the file layer (decompress, facts, mesh) of shape 0: %d models median %.2f ms, worst %.2f ms\n", nw, whole[nw / 2] * 1e3, whole[nw - 1] * 1e3);
    printf("total time %.1f s\n", now() - start);
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("romfs")
    p.add_argument("--cc", default="clang")
    p.add_argument("--limit", type=int, default=0, help="read only the first N model files (0: all)")
    a = p.parse_args()
    romfs = Path(a.romfs)
    if not (romfs / "Model").is_dir() or not (romfs / "Pack" / "ZsDic.pack.zs").is_file():
        raise SystemExit("%s has no Model/ and Pack/ZsDic.pack.zs: it is not the game's unpacked RomFS folder" % romfs)
    names = sorted(f for f in os.listdir(romfs / "Model") if f.endswith(".bfres.zs") and ".anim." not in f)
    if a.limit:
        names = names[:a.limit]
    extra = {"creationflags": subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS} if os.name == "nt" else {}
    with tempfile.TemporaryDirectory(prefix="model-mesh-check-") as tmp:
        base = Path(tmp).resolve()
        src, exe, lst = base / "check.c", base / ("check.exe" if os.name == "nt" else "check"), base / "list.txt"
        src.write_text(HARNESS, encoding="utf-8")
        lst.write_text("\n".join(names) + "\n", encoding="utf-8")
        objs = []
        for z in ZSTD_FILES:
            o = base / (Path(z).stem + ".o")
            r = subprocess.run([a.cc, "-c", "-O2", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(ZSTD), str(ZSTD / z), "-o", str(o)], **extra)
            if r.returncode:
                raise SystemExit("zstd did not compile")
            objs.append(str(o))
        srcs = [str(src)] + [str(HOST / f) for f in ("oot_model_mesh.c", "oot_model.c", "oot_romfs.c", "oot_heart_containers.c")]
        r = subprocess.run([a.cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-DHEART_CONTAINERS_NO_GAME", "-I", str(HOST), "-I", str(ZSTD)] + srcs + objs + ["-lm", "-o", str(exe)], **extra)
        if r.returncode:
            raise SystemExit("the check did not compile")
        started = time.time()
        r = subprocess.run([str(exe), str(romfs), str(lst)], capture_output=True, text=True, **extra)
        print(r.stdout, end="")
        print(r.stderr, end="")
        print("(wall time %.1f s)" % (time.time() - started))
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
