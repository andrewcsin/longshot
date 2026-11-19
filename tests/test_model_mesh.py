"""The geometry of a model's shape for the map editor (host/oot_model_mesh.c): the vertex positions in every format the reader knows, the
triangles, the levels of detail, the pose, and the helpers on a mesh (connected pieces and their names, a ray, the nearest triangle,
decimation, the cache with its byte cap).

No game file: model files of version 10 are built here from invented values, with the structures the reader reads (the FRES header, FMDL,
FSKL with bones, FVTX with its attributes, FSHP with its meshes, a bare FMAT, the buffer info and the GPU data), at the offsets the
real files have them (docs/map-data.md, "The model's vertex and index data"). The C harness prints what it reads; this file computes the
same from the invented values (its own half-float, normalised-integer and matrix code) and compares. Then the file is cut at every length
and each 8-byte word of it overwritten with four values: each load is refused with a reason or gives meshes whose every index is in range,
with the sanitizer where the compiler has it. The helpers are checked on meshes made by hand, with cases worked out on paper. The cache runs
on a made RomFS folder (a zstd frame with a dictionary of this test's making).

    python -I -B tests/test_model_mesh.py [--cc gcc]
"""
import argparse
import math
import os
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

import zstandard

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"
ZSTD = ROOT / "third_party" / "zstd" / "lib"
ZSTD_FILES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
              "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c",
              "decompress/zstd_decompress_block.c"]


# ---- the invented model file

class Img:
    def __init__(self):
        self.b = bytearray(0x100)

    def alloc(self, n, align=8):
        self.b += bytes(-len(self.b) % align)
        off = len(self.b)
        self.b += bytes(n)
        return off

    def w(self, off, fmt, *v):
        struct.pack_into("<" + fmt, self.b, off, *v)

    def name(self, off, s):
        if not s:
            return
        at = self.alloc(2 + len(s) + 1, 2)
        self.w(at, "H", len(s))
        self.b[at + 2:at + 2 + len(s)] = s.encode()
        self.w(off, "Q", at)


def half(v):
    return struct.pack("<e", v)


def pack_position(fmt, v):
    """one vertex position's bytes in a format (the file's code: channels << 8 | type)"""
    x, y, z = v
    if fmt == 0x1805:
        return struct.pack("<3f", x, y, z)
    if fmt == 0x1905:
        return struct.pack("<4f", x, y, z, 1.0)
    if fmt == 0x1505:
        return half(x) + half(y) + half(z) + half(1.0)
    if fmt == 0x1501:
        return struct.pack("<4H", *(round(c * 65535) for c in (x, y, z, 1.0)))
    if fmt == 0x1502:
        return struct.pack("<4h", *(round(c * 32767) for c in (x, y, z, 1.0)))
    if fmt == 0x0B01:
        return bytes(round(c * 255) for c in (x, y, z, 1.0))
    if fmt == 0x0B02:
        return struct.pack("<4b", *(round(c * 127) for c in (x, y, z, 1.0)))
    if fmt == 0x0E01:
        return struct.pack("<I", sum(round(c * 1023) << (10 * k) for k, c in enumerate((x, y, z))) | 3 << 30)
    if fmt == 0x0E02:
        return struct.pack("<I", sum((round(c * 511) & 1023) << (10 * k) for k, c in enumerate((x, y, z))))
    raise ValueError(fmt)


FORMAT_WIDTH = {0x1805: 12, 0x1905: 16, 0x1505: 8, 0x1501: 8, 0x1502: 8, 0x0B01: 4, 0x0B02: 4, 0x0E01: 4, 0x0E02: 4}


def unpack_position(fmt, raw):
    """what the format's bytes mean: the expected float triple (the decoding as the format's own definition says)"""
    if fmt in (0x1805, 0x1905):
        return struct.unpack("<3f", raw[:12])
    if fmt == 0x1505:
        return struct.unpack("<3e", raw[:6])
    if fmt == 0x1501:
        return tuple(c / 65535 for c in struct.unpack("<3H", raw[:6]))
    if fmt == 0x1502:
        return tuple(max(-1.0, c / 32767) for c in struct.unpack("<3h", raw[:6]))
    if fmt == 0x0B01:
        return tuple(c / 255 for c in raw[:3])
    if fmt == 0x0B02:
        return tuple(max(-1.0, c / 127) for c in struct.unpack("<3b", raw[:3]))
    w = struct.unpack("<I", raw[:4])[0]
    f = [(w >> (10 * k)) & 1023 for k in range(3)]
    if fmt == 0x0E01:
        return tuple(c / 1023 for c in f)
    return tuple(max(-1.0, (c - 1024 if c >= 512 else c) / 511) for c in f)


BONE = ("Root", -1, (1, 1, 1), (0, 0, 0), (0, 0, 0))   # name, parent, scale, euler rotation, translation


def bone_world(b):
    """the bone's rest pose as the reader makes it: [R*S | t], R = Rz * Ry * Rx"""
    _, _, sc, (rx, ry, rz), tr = b
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    r = [[cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx], [sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx], [-sy, cy * sx, cy * cx]]
    return [[r[i][j] * sc[j] for j in range(3)] + [tr[i]] for i in range(3)]


def apply_pose(m, p):
    return tuple(sum(m[i][j] * p[j] for j in range(3)) + m[i][3] for i in range(3))



def meshlet_buffer(ml):
    """a meshlet buffer from its levels of detail: header (origin, step, flags, running meshlet totals), the meshlets' records, then each
    meshlet's bits (its vertices' offsets from its base at the widths it names, padding bits for the normals and the rest, then its triangles'
    indices at the smallest width that addresses its vertices)"""
    flags = ml.get("flags", 0)
    stride = 40 + 8 * (bool(flags & 0x2000) + bool(flags & 0x10000)) + 8 * (bool(flags & 0x400) + bool(flags & 0x800))
    meshlets = [m for level in ml["levels"] for m in level]
    totals, run = [], 0
    for level in ml["levels"]:
        run += len(level)
        totals.append(run)
    totals += [run] * (16 - len(totals))
    head = struct.pack("<3ff", *ml["origin"], ml["step"]) + struct.pack("<I", flags) + struct.pack("<16I", *totals)
    records_end = stride * len(meshlets)
    data = bytearray()
    recs = bytearray()
    for m in meshlets:
        wx, wy, wz = m["widths"]
        extra = m.get("extra_bits", 14)
        bpv = wx + wy + wz + extra
        nv, nt = len(m["verts"]), len(m["tris"])
        ib = 1
        while (1 << ib) < nv:
            ib += 1
        bits = 0
        nbits = 0
        for (ox, oy, oz) in m["verts"]:
            for val, w in ((ox, wx), (oy, wy), (oz, wz), (0x2A5A5A5A & ((1 << extra) - 1), extra)):
                assert val < (1 << w) or w == 0, (val, w)
                bits |= val << nbits
                nbits += w
        for t in m["tris"]:
            for i in t:
                assert i < (1 << ib)
                bits |= i << nbits
                nbits += ib
        start = records_end + len(data)
        data += bits.to_bytes((nbits + 7) // 8, "little")
        bx, by, bz = m["base"]
        w0 = bx | by << 21 | bz << 42
        words = [w0 & 0xFFFFFFFF, w0 >> 32, 0, 0, nt << 16 | nv << 24, 7 | start << 4, bpv | 126 << 9 | wx << 16 | wy << 21 | wz << 26, 0]
        words += [0] * (stride // 4 - len(words))
        recs += struct.pack("<%dI" % (stride // 4), *words)
    return head + bytes(recs) + bytes(data)


def meshlet_expected(ml, lod):
    """the positions and triangles a level of detail should decode to"""
    lod = min(max(lod, 0), len(ml["levels"]) - 1)
    P, T = [], []
    for m in ml["levels"][lod]:
        v0 = len(P)
        for (ox, oy, oz) in m["verts"]:
            P.append(tuple(ml["origin"][a] + (m["base"][a] + (ox, oy, oz)[a]) * ml["step"] for a in range(3)))
        T += [tuple(v0 + i for i in t) for t in m["tris"]]
    return P, T


def build(bones, vbs, shapes, nvb_extra=0):
    """bones: [(name, parent, scale, euler, translate)]. vbs: [dict(attrs=[(name, fmt, offset, buffer)], stride, data=bytes, count=int)].
    shapes: [dict(vb, infl, bone, flags, meshes=[dict(prim, ifmt, idx=[...], first)], box=(centre, extent) or None)]"""
    img = Img()
    img.b[0:4] = b"FRES"
    img.b[8:12] = bytes([0, 4, 10, 0])
    img.b[0x0C:0x0E] = b"\xff\xfe"
    img.w(0xDC, "H", 1)
    img.name(0x20, "Proj.Model")
    fm = img.alloc(0x78)
    img.b[fm:fm + 4] = b"FMDL"
    img.w(0x28, "Q", fm)
    img.name(fm + 8, "Model")
    sk = img.alloc(0x40)
    img.b[sk:sk + 4] = b"FSKL"
    img.w(sk + 4, "I", 0x1100)
    ba = img.alloc(0x58 * len(bones))
    for i, b in enumerate(bones):
        o = ba + 0x58 * i
        img.name(o, b[0])
        img.w(o + 0x22, "h", b[1])
        img.w(o + 0x24, "h", -1)
        img.w(o + 0x26, "h", -1)
        img.w(o + 0x30, "3f", *b[2])
        img.w(o + 0x3C, "4f", *b[3], 0.0)
        img.w(o + 0x4C, "3f", *b[4])
    img.w(sk + 0x10, "Q", ba)
    img.w(sk + 0x38, "H", len(bones))
    img.w(fm + 0x18, "Q", sk)
    # the GPU data first (offsets from its start), the file's structures name them
    gpu = bytearray()

    def gpu_put(data, align):
        gpu.extend(bytes(-len(gpu) % align))
        at = len(gpu)
        gpu.extend(data)
        return at

    vb_arr = img.alloc(0x58 * max(1, len(vbs)))
    for i, vb in enumerate(vbs):
        o = vb_arr + 0x58 * i
        img.b[o:o + 4] = b"FVTX"
        at = img.alloc(16 * len(vb["attrs"]))
        for k, (nm, fmt, off, buf) in enumerate(vb["attrs"]):
            img.name(at + 16 * k, nm)
            img.w(at + 16 * k + 8, "I", fmt)
            img.w(at + 16 * k + 0xC, "HH", off, buf)
        img.w(o + 8, "Q", at)
        sizes, strides = img.alloc(16), img.alloc(16)
        img.w(sizes, "I", vb.get("size", len(vb["data"])))
        img.w(strides, "I", vb["stride"])
        img.w(o + 0x30, "Q", sizes)
        img.w(o + 0x38, "Q", strides)
        img.w(o + 0x48, "I", gpu_put(vb["data"], 256))
        img.b[o + 0x4C] = len(vb["attrs"])
        img.b[o + 0x4D] = vb.get("buffers", 1)
        img.w(o + 0x50, "I", vb["count"])
    img.w(fm + 0x20, "Q", vb_arr)
    img.w(fm + 0x68, "H", len(vbs))
    sh_arr = img.alloc(0x60 * len(shapes))
    for i, s in enumerate(shapes):
        o = sh_arr + 0x60 * i
        img.b[o:o + 4] = b"FSHP"
        img.w(o + 4, "I", s.get("flags", 2))
        img.name(o + 8, "Shape%d" % i)
        img.w(o + 0x52, "H", 0)
        img.w(o + 0x54, "H", s.get("bone", 0))
        img.w(o + 0x56, "H", s["vb"])
        img.b[o + 0x5A] = s.get("infl", 0)
        meshes = s["meshes"]
        if s.get("meshlet"):   # a meshlet shape: its record names a buffer (size and place), and the level count
            ml = s["meshlet"]
            buf = meshlet_buffer(ml)
            rec = img.alloc(0x50)
            bi, bo = img.alloc(8), img.alloc(8)
            img.w(bi, "I", len(buf) if "size" not in ml else ml["size"])
            img.w(bo, "Q", gpu_put(buf, 64))
            img.w(rec + 0x10, "Q", bi)
            img.w(rec + 0x18, "Q", bo)
            img.b[rec + 0x44] = ml.get("buffers", 1)
            img.b[rec + 0x45] = ml.get("lods", len(ml["levels"]))
            img.w(o + 0x18, "Q", rec)
            if s.get("box"):
                c, e = s["box"]
                ba2 = img.alloc(24)
                img.w(ba2, "6f", *c, *e)
                img.w(o + 0x38, "Q", ba2)
            continue
        img.b[o + 0x5B] = len(meshes)
        ma = img.alloc(0x38 * max(1, len(meshes)))
        for k, m in enumerate(meshes):
            mo = ma + 0x38 * k
            width = {0: 1, 1: 2, 2: 4}[m["ifmt"]]
            code = {0: "B", 1: "H", 2: "I"}[m["ifmt"]]
            img.w(mo + 0x20, "I", gpu_put(struct.pack("<%d%s" % (len(m["idx"]), code), *m["idx"]), 16))
            img.w(mo + 0x24, "I", m["prim"])
            img.w(mo + 0x28, "I", m["ifmt"])
            img.w(mo + 0x2C, "I", len(m["idx"]))
            img.w(mo + 0x30, "I", m.get("first", 0))
        img.w(o + 0x18, "Q", ma)
        if s.get("box"):
            c, e = s["box"]
            ba2 = img.alloc(24 * len(meshes))
            for k in range(len(meshes)):
                img.w(ba2 + 24 * k, "6f", *c, *e)
            img.w(o + 0x38, "Q", ba2)
    img.w(fm + 0x28, "Q", sh_arr)
    img.w(fm + 0x6A, "H", len(shapes))
    mat = img.alloc(0xB0)
    img.b[mat:mat + 4] = b"FMAT"
    img.w(fm + 0x38, "Q", mat)
    img.w(fm + 0x6C, "H", 1)
    # the buffer info and the GPU data last
    start = img.alloc(0, 256)
    img.b += gpu
    info = img.alloc(0x10)
    img.w(info + 8, "Q", start)
    img.w(0xB0, "Q", info)
    return bytes(img.b)


def vb_of(fmt, points, stride=None, extra=(("_n0", 0x0E02, None),), offset=0, pad=b""):
    """a vertex buffer of one buffer: the position at offset in a format, the rest of each vertex filled with a mark"""
    w = FORMAT_WIDTH[fmt]
    stride = stride or offset + w + len(pad) + 4
    data = b""
    for p in points:
        raw = pack_position(fmt, p)
        data += (b"\xA5" * offset) + raw + (b"\x5A" * (stride - offset - len(raw)))
    return dict(attrs=[("_n0", 0x0E02, offset + w, 0), ("_p0", fmt, offset, 0)], stride=stride, data=data, count=len(points))


HARNESS = r"""
#include "oot_model_mesh.h"
#include "oot_model_class.h"
#include "oot_romfs.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *hos_romfs_dir;
int hos_mods_romfs(const char *rel, char *out, size_t cap) { (void)rel; (void)out; (void)cap; return 0; }
void hos_log(const char *fmt, ...) { (void)fmt; }

static int failed;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failed = 1; } } while (0)
#define NEAR(a, b) (fabs((double)(a) - (double)(b)) < 1e-4)

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(*n + 1);
    if (fread(d, 1, *n, f) != *n) { free(d); d = NULL; }
    fclose(f);
    return d;
}

static void dump(const char *path) {
    size_t n;
    uint8_t *d = slurp(path, &n);
    char why[300];
    ModelFile *m = model_load_bytes(d, n, why, sizeof why);
    if (!m) { printf("FACTS REFUSED %s\n", why); return; }
    for (int i = 0; i < model_shape_count(m); i++) {
        const ModelShape *s = model_shape(m, i);
        for (int l = 0; l < (s->lod_count ? s->lod_count : 3); l++) {   /* (a meshlet shape has no count here: asks for 3, the file's own answer says how many it has) */
            ModelMesh mesh;
            if (!model_mesh_from_bytes(d, n, m, i, l, &mesh, why, sizeof why)) { CHECK(why[0] && !mesh.pos && !mesh.tri); printf("S %d L %d REFUSED %d %s\n", i, l, mesh.reason, why); continue; }
            printf("S %d L %d OK lod %d lods %d pose %d fmt 0x%x verts %u tris %u\n", i, l, mesh.lod, mesh.lod_count, mesh.pose, mesh.format, mesh.vertex_count, mesh.tri_count);
            for (uint32_t v = 0; v < mesh.vertex_count; v++) printf("P %.5f %.5f %.5f\n", mesh.pos[3 * v], mesh.pos[3 * v + 1], mesh.pos[3 * v + 2]);
            for (uint32_t t = 0; t < mesh.tri_count; t++) printf("T %u %u %u\n", mesh.tri[3 * t], mesh.tri[3 * t + 1], mesh.tri[3 * t + 2]);
            printf("B %.5f %.5f %.5f %.5f %.5f %.5f local %.5f %.5f %.5f %.5f %.5f %.5f\n", mesh.bmin[0], mesh.bmin[1], mesh.bmin[2], mesh.bmax[0], mesh.bmax[1], mesh.bmax[2],
                   mesh.local_min[0], mesh.local_min[1], mesh.local_min[2], mesh.local_max[0], mesh.local_max[1], mesh.local_max[2]);
            model_mesh_free(&mesh);
            model_mesh_free(&mesh);   /* (twice: safe) */
        }
    }
    model_free(m);
    free(d);
}

static void sane_mesh(const ModelMesh *mesh) {
    for (uint32_t i = 0; i < mesh->tri_count * 3; i++) CHECK(mesh->tri[i] < mesh->vertex_count);
    for (uint32_t i = 0; i < mesh->vertex_count * 3; i++) CHECK(isfinite(mesh->pos[i]));
}

/* every shape and level of one file as it is: refused with a reason, or sane */
static void load_all(const uint8_t *d, size_t n, int *loaded, int *refused) {
    char why[300];
    ModelFile *m = model_load_bytes(d, n, why, sizeof why);
    if (!m) { (*refused)++; CHECK(why[0]); return; }
    for (int i = 0; i < model_shape_count(m); i++)
        for (int l = -1; l < 4; l++) {
            ModelMesh mesh;
            if (model_mesh_from_bytes(d, n, m, i, l, &mesh, why, sizeof why)) {
                (*loaded)++;
                sane_mesh(&mesh);
                ModelPieces p;
                CHECK(model_mesh_pieces(&mesh, &p));
                CHECK(p.count >= 0 && p.tri_count == mesh.tri_count);
                model_pieces_free(&p);
            } else { (*refused)++; CHECK(why[0] && !mesh.pos); }
            model_mesh_free(&mesh);
        }
    model_free(m);
}

static void cuts(const char *path) {
    size_t n;
    uint8_t *d = slurp(path, &n);
    int loaded = 0, refused = 0;
    for (size_t k = 0; k <= n; k++) {
        uint8_t *copy = malloc(k + 1);   /* (a copy of exactly k bytes: the sanitizer sees any read past it) */
        memcpy(copy, d, k);
        load_all(copy, k, &loaded, &refused);
        free(copy);
    }
    printf("cuts %zu: %d loaded, %d refused\n", n, loaded, refused);
    free(d);
}

static void words(const char *path) {
    size_t n;
    uint8_t *d = slurp(path, &n);
    int loaded = 0, refused = 0, files = 0;
    const uint64_t values[] = {0, 0xFFFFFFFFFFFFFFFFull, 0x00000000FFFFFFFFull, 0x7FFFFFFF00000001ull, 0x0000000100000100ull};
    uint8_t *copy = malloc(n);
    for (size_t off = 0; off + 8 <= n; off += 8)
        for (size_t v = 0; v < sizeof values / sizeof *values; v++) {
            memcpy(copy, d, n);
            memcpy(copy + off, &values[v], 8);
            load_all(copy, n, &loaded, &refused);
            files++;
        }
    printf("words %d files: %d loaded, %d refused\n", files, loaded, refused);
    free(copy);
    free(d);
}

/* ---- the helpers on meshes made by hand */

static ModelMesh make(const float *pos, uint32_t nv, const uint32_t *tri, uint32_t nt) {
    ModelMesh m;
    memset(&m, 0, sizeof m);
    m.pos = malloc(nv * 12 + 4), m.tri = malloc(nt * 12 + 4);
    memcpy(m.pos, pos, nv * 12), memcpy(m.tri, tri, nt * 12);
    m.vertex_count = nv, m.tri_count = nt;
    return m;
}

static void rays(void) {
    /* a triangle in the z = 0 plane: (0,0,0) (2,0,0) (0,2,0), and another over it at z = 1 */
    const float pos[] = {0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1, 2, 0, 1, 0, 2, 1};
    const uint32_t tri[] = {0, 1, 2, 3, 4, 5};
    ModelMesh m = make(pos, 6, tri, 2);
    ModelMeshHit h;
    const float down[3] = {0, 0, -1}, up[3] = {0, 0, 1};
    float o[3] = {0.5f, 0.5f, 5};
    CHECK(model_mesh_ray(&m, NULL, NULL, o, down, &h) && h.tri == 1 && NEAR(h.t, 4) && NEAR(h.point[2], 1) && NEAR(h.point[0], 0.5) && h.piece == -1);
    o[2] = -3;
    CHECK(model_mesh_ray(&m, NULL, NULL, o, up, &h) && h.tri == 0 && NEAR(h.t, 3) && NEAR(h.point[2], 0));   /* from below: a back face counts */
    o[0] = 3, o[1] = 3, o[2] = 5;
    CHECK(!model_mesh_ray(&m, NULL, NULL, o, down, &h));   /* beside it */
    o[0] = 1.5f, o[1] = 1.5f;   /* x + y = 3 > 2: outside the triangle */
    CHECK(!model_mesh_ray(&m, NULL, NULL, o, down, &h));
    o[0] = 0.5f, o[1] = 0.5f, o[2] = -3;
    CHECK(!model_mesh_ray(&m, NULL, NULL, o, down, &h));   /* it points away from both */
    const float side[3] = {1, 0, 0};
    o[2] = 0.5f;
    CHECK(!model_mesh_ray(&m, NULL, NULL, o, side, &h));   /* between them, parallel to both */
    /* placed: scaled by 2 and moved by (10, 0, 0): the lower triangle is (10,0,0) (14,0,0) (10,4,0) */
    const float xf[12] = {2, 0, 0, 10, 0, 2, 0, 0, 0, 0, 2, 0};
    float p[3] = {11, 1, 20};
    CHECK(model_mesh_ray(&m, NULL, xf, p, down, &h) && h.tri == 1 && NEAR(h.t, 18) && NEAR(h.point[2], 2));   /* the upper one is at z = 2 */
    float dir2[3] = {0, 0, -3};
    CHECK(model_mesh_ray(&m, NULL, xf, p, dir2, &h) && NEAR(h.t, 6) && NEAR(h.point[2], 2));   /* t counts in the direction given */
    p[0] = 9.5f;
    CHECK(!model_mesh_ray(&m, NULL, xf, p, down, &h));
    const float flat[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0};
    p[0] = 0.5f;
    CHECK(!model_mesh_ray(&m, NULL, flat, p, down, &h));   /* a placement that cannot be inverted */
    CHECK(!model_mesh_ray(NULL, NULL, NULL, p, down, &h) && !model_mesh_ray(&m, NULL, NULL, NULL, down, &h));
    model_mesh_free(&m);
}

static void nearest(void) {
    const float pos[] = {0, 0, 0, 2, 0, 0, 0, 2, 0};
    const uint32_t tri[] = {0, 1, 2};
    ModelMesh m = make(pos, 3, tri, 1);
    ModelMeshHit h;
    float p[3] = {0.5f, 0.5f, 0.3f};
    CHECK(model_mesh_nearest(&m, NULL, NULL, p, 0.5f, &h) && h.tri == 0 && NEAR(h.t, 0.3) && NEAR(h.point[0], 0.5) && NEAR(h.point[1], 0.5) && NEAR(h.point[2], 0));
    CHECK(!model_mesh_nearest(&m, NULL, NULL, p, 0.2f, &h));
    p[0] = 3, p[1] = 0, p[2] = 0;   /* beside the corner (2, 0, 0) */
    CHECK(model_mesh_nearest(&m, NULL, NULL, p, 1.0f, &h) && NEAR(h.t, 1) && NEAR(h.point[0], 2) && NEAR(h.point[1], 0));
    CHECK(!model_mesh_nearest(&m, NULL, NULL, p, 0.9f, &h));
    p[0] = 2, p[1] = 2, p[2] = 0;   /* beside the hypotenuse x + y = 2: the nearest point is (1, 1, 0), at sqrt(2) */
    CHECK(model_mesh_nearest(&m, NULL, NULL, p, 1.5f, &h) && NEAR(h.t, sqrt(2.0)) && NEAR(h.point[0], 1) && NEAR(h.point[1], 1));
    p[0] = -1, p[1] = 1, p[2] = 0;   /* beside the edge x = 0 */
    CHECK(model_mesh_nearest(&m, NULL, NULL, p, 1.5f, &h) && NEAR(h.t, 1) && NEAR(h.point[0], 0) && NEAR(h.point[1], 1));
    /* placed by a scale of 3: distances are the point's own space's: the triangle is (0,0,0) (6,0,0) (0,6,0) */
    const float xf[12] = {3, 0, 0, 0, 0, 3, 0, 0, 0, 0, 3, 0};
    p[0] = 1, p[1] = 1, p[2] = 2;
    CHECK(model_mesh_nearest(&m, NULL, xf, p, 2.5f, &h) && NEAR(h.t, 2) && NEAR(h.point[2], 0));
    CHECK(!model_mesh_nearest(&m, NULL, xf, p, 1.5f, &h) && !model_mesh_nearest(&m, NULL, xf, p, -1.0f, &h));
    model_mesh_free(&m);
}

static void decimate(void) {
    float pos[36];
    uint32_t tri[30], out[30];
    for (int i = 0; i < 12; i++) pos[3 * i] = (float)i, pos[3 * i + 1] = pos[3 * i + 2] = 0;
    for (int t = 0; t < 10; t++) tri[3 * t] = (uint32_t)t, tri[3 * t + 1] = (uint32_t)t + 1, tri[3 * t + 2] = (uint32_t)t + 2;
    ModelMesh m = make(pos, 12, tri, 10);
    CHECK(model_mesh_decimate(&m, 4, out) == 4 && out[0] == 0 && out[3] == 3 && out[6] == 6 && out[9] == 9 && out[10] == 10);   /* every 3rd: 0, 3, 6, 9 */
    CHECK(model_mesh_decimate(&m, 5, out) == 5 && out[3] == 2 && out[12] == 8);                                                  /* every 2nd */
    CHECK(model_mesh_decimate(&m, 3, out) == 3 && out[3] == 4 && out[6] == 8);                                                   /* every 4th: 0, 4, 8 */
    CHECK(model_mesh_decimate(&m, 20, out) == 10 && out[27] == 9 && out[0] == 0);
    CHECK(model_mesh_decimate(&m, 0, out) == 0 && model_mesh_decimate(NULL, 5, out) == 0);
    CHECK(model_mesh_decimate(&m, 1, out) == 1 && out[0] == 0);
    model_mesh_free(&m);
}

/* a quad of two triangles, its corners at (x0, y0) to (x1, y1) on the plane z; its six corners are its own (a seam: the two triangles do not share a vertex) */
static uint32_t quad(float *pos, uint32_t *tri, uint32_t *nv, uint32_t *nt, float x0, float y0, float x1, float y1, float z) {
    const uint32_t v = *nv;
    const float c[6][3] = {{x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y0, z}, {x1, y1, z}, {x0, y1, z}};
    for (int i = 0; i < 6; i++) memcpy(pos + 3 * (*nv)++, c[i], 12);
    tri[3 * (*nt) + 0] = v, tri[3 * (*nt) + 1] = v + 1, tri[3 * (*nt) + 2] = v + 2;
    tri[3 * (*nt) + 3] = v + 3, tri[3 * (*nt) + 4] = v + 4, tri[3 * (*nt) + 5] = v + 5;
    *nt += 2;
    return v;
}

static ModelMesh scene(int variant, int *names_out) {
    float pos[200];
    uint32_t tri[200], nv = 0, nt = 0;
    (void)names_out;
    quad(pos, tri, &nv, &nt, 0, 0, 1, 1, 0);          /* A: area 1, centre (0.5, 0.5, 0) */
    quad(pos, tri, &nv, &nt, 5, 0, 6, 1, 0);          /* B ... */
    quad(pos, tri, &nv, &nt, 6, 0, 7, 1, 0);          /* ... and C share the edge x = 6: one piece of 4 triangles, centre (6, 0.5, 0) */
    quad(pos, tri, &nv, &nt, 1.0004f, 1, 2, 2, 0);    /* D: its corner (1.0004, 1, 0) is 0.0004 from A's (1, 1, 0): welded into A */
    quad(pos, tri, &nv, &nt, 10.002f, 0, 11, 1, 0);   /* E: 0.002 from nothing (apart) */
    quad(pos, tri, &nv, &nt, 10, 0, 10.002f, 1, 0);   /* F: its edge at x = 10.002 meets E's: welded; F is thin (area 0.002) */
    quad(pos, tri, &nv, &nt, 0, 0, 3, 3, 2);          /* G: a big pane at z = 2 above A: its corner (0, 0, 2) is far from A's */
    if (variant == 1) {   /* the same triangles in the reverse order, with the vertices renumbered the other way round */
        float pos2[200];
        uint32_t tri2[200];
        for (uint32_t v = 0; v < nv; v++) memcpy(pos2 + 3 * (nv - 1 - v), pos + 3 * v, 12);
        for (uint32_t t = 0; t < nt; t++)
            for (int k = 0; k < 3; k++) tri2[3 * (nt - 1 - t) + k] = nv - 1 - tri[3 * t + (2 - k)];
        return make(pos2, nv, tri2, nt);
    }
    return make(pos, nv, tri, nt);
}

static void pieces(void) {
    ModelMesh m = scene(0, NULL);
    ModelPieces p;
    CHECK(model_mesh_pieces(&m, &p));
    /* A+D (4 triangles), B+C (4), E+F (4), G (2): by centre in millimetres: A+D's x is near 1.0, B+C's 6.0, E+F's ~10.5, G's 1.5: order A+D, G, B+C, E+F */
    CHECK(p.count == 4 && p.tri_count == m.tri_count);
    CHECK(p.piece[0].count == 4 && p.piece[1].count == 2 && p.piece[2].count == 4 && p.piece[3].count == 4);
    CHECK(NEAR(p.piece[1].area, 9) && NEAR(p.piece[1].centre[0], 1.5) && NEAR(p.piece[1].centre[1], 1.5) && NEAR(p.piece[1].centre[2], 2));
    CHECK(NEAR(p.piece[2].area, 2) && NEAR(p.piece[2].centre[0], 6) && NEAR(p.piece[2].centre[1], 0.5) && NEAR(p.piece[2].centre[2], 0));
    /* A+D: A (area 1, centre 0.5, 0.5) and D (area 0.9996 x 1 = 0.9996, centre (1.5002, 1.5)): area-weighted centre */
    const double aD = 0.9996, cx = (1.0 * 0.5 + aD * 1.5002) / (1.0 + aD), cy = (1.0 * 0.5 + aD * 1.5) / (1.0 + aD);
    CHECK(NEAR(p.piece[0].area, 1 + aD) && NEAR(p.piece[0].centre[0], cx) && NEAR(p.piece[0].centre[1], cy));
    CHECK(NEAR(p.piece[0].bmin[0], 0) && NEAR(p.piece[0].bmax[0], 2) && NEAR(p.piece[0].bmax[1], 2));
    float u[3];
    model_piece_unit_normal(&p.piece[1], u);   /* the quads' triangles run counter-clockwise seen from +z */
    CHECK(NEAR(u[0], 0) && NEAR(u[1], 0) && NEAR(u[2], 1) && NEAR(p.piece[1].normal[2], 9));
    /* the triangle numbers of each piece, ascending, and the piece of each */
    for (int i = 0; i < p.count; i++)
        for (uint32_t k = 0; k < p.piece[i].count; k++) {
            CHECK(p.piece_of_tri[p.order[p.piece[i].first + k]] == i);
            CHECK(k == 0 || p.order[p.piece[i].first + k] > p.order[p.piece[i].first + k - 1]);
        }
    CHECK(p.piece[1].count == 2 && p.order[p.piece[1].first] == 12 && p.order[p.piece[1].first + 1] == 13);   /* G is the last quad: triangles 12 and 13 */
    /* the helpers return the piece they meet */
    ModelMeshHit h;
    const float down[3] = {0, 0, -1};
    float o[3] = {2.5f, 2.5f, 9};
    CHECK(model_mesh_ray(&m, &p, NULL, o, down, &h) && h.piece == 1 && h.tri >= 12);
    o[0] = 5.5f, o[1] = 0.5f;
    CHECK(model_mesh_ray(&m, &p, NULL, o, down, &h) && h.piece == 2 && NEAR(h.t, 9));
    float pt[3] = {6.5f, 0.5f, 0.2f};
    CHECK(model_mesh_nearest(&m, &p, NULL, pt, 0.5f, &h) && h.piece == 2 && NEAR(h.t, 0.2));
    /* names */
    ModelPieceName nm[4];
    char text[64];
    for (int i = 0; i < 4; i++) model_piece_name(&p, i, &nm[i]);
    CHECK(nm[2].mm[0] == 6000 && nm[2].mm[1] == 500 && nm[2].mm[2] == 0 && nm[2].tris == 4 && nm[1].mm[2] == 2000 && nm[1].tris == 2);
    CHECK(model_piece_name_text(&nm[2], text, sizeof text) && !strcmp(text, "6000,500,0:4"));
    ModelPieceName back;
    CHECK(model_piece_name_parse(text, &back) && back.mm[0] == 6000 && back.mm[1] == 500 && back.mm[2] == 0 && back.tris == 4);
    ModelPieceName neg = {{-12, 3400, -56}, 48};
    CHECK(model_piece_name_text(&neg, text, sizeof text) && !strcmp(text, "-12,3400,-56:48") && model_piece_name_parse(text, &back) && back.mm[0] == -12 && back.mm[2] == -56 && back.tris == 48);
    CHECK(!model_piece_name_text(&neg, text, 5));
    CHECK(!model_piece_name_parse("", &back) && !model_piece_name_parse("1,2,3", &back) && !model_piece_name_parse("1,2,3:", &back) && !model_piece_name_parse("1,2:3", &back) &&
          !model_piece_name_parse("a,2,3:4", &back) && !model_piece_name_parse("1,2,3:4x", &back) && !model_piece_name_parse("1,2,3:-4", &back) && !model_piece_name_parse(NULL, &back));
    /* found again after a reload: the same mesh, made again (here: made in another order of its triangles and vertices) */
    ModelMesh m2 = scene(1, NULL);
    ModelPieces p2;
    CHECK(model_mesh_pieces(&m2, &p2) && p2.count == 4);
    for (int i = 0; i < 4; i++) {
        CHECK(p2.piece[i].count == p.piece[i].count && NEAR(p2.piece[i].centre[0], p.piece[i].centre[0]) && NEAR(p2.piece[i].area, p.piece[i].area));
        int at = -2;
        CHECK(model_piece_find(&p2, &nm[i], 0.05f, &at) == MODEL_PIECE_EXACT && at == i);
    }
    /* the mesh changed: one pane moved by 2 cm (same triangle count): not exact, near within tolerance, missing beyond it */
    ModelMesh m3 = scene(0, NULL);
    for (uint32_t v = 6; v < 18; v++) m3.pos[3 * v + 2] += 0.02f;   /* B and C: their six + six vertices */
    ModelPieces p3;
    CHECK(model_mesh_pieces(&m3, &p3) && p3.count == 4);
    int at = -2;
    CHECK(model_piece_find(&p3, &nm[2], 0.05f, &at) == MODEL_PIECE_NEAR && at >= 0 && p3.piece[at].count == 4 && NEAR(p3.piece[at].centre[2], 0.02));
    CHECK(model_piece_find(&p3, &nm[2], 0.01f, &at) == MODEL_PIECE_MISSING && at == -1);
    CHECK(model_piece_find(&p3, &nm[0], 0.05f, &at) == MODEL_PIECE_EXACT && at == 0);
    /* the mesh changed: B's two triangles gone: the piece with 4 triangles at (6, 0.5, 0) has 2 now, and nothing of 4 is near */
    ModelMesh m4 = scene(0, NULL);
    m4.tri_count -= 2;   /* (G's two: the last) */
    m4.tri_count = 12;
    ModelPieces p4;
    CHECK(model_mesh_pieces(&m4, &p4) && p4.count == 3);
    CHECK(model_piece_find(&p4, &nm[1], 100.0f, &at) == MODEL_PIECE_MISSING && at == -1);   /* G is gone, whatever the tolerance: no piece of 2 triangles */
    CHECK(model_piece_find(&p4, &nm[2], 0.05f, &at) == MODEL_PIECE_EXACT);
    /* a changed piece: B and C lose one triangle each */
    ModelMesh m5 = scene(0, NULL);
    uint32_t keep[200], nk = 0;
    for (uint32_t t = 0; t < m5.tri_count; t++)
        if (t != 2 && t != 4) memcpy(keep + 3 * nk++, m5.tri + 3 * t, 12);
    memcpy(m5.tri, keep, 12 * nk), m5.tri_count = nk;
    ModelPieces p5;
    CHECK(model_mesh_pieces(&m5, &p5));
    CHECK(model_piece_find(&p5, &nm[2], 1.0f, &at) == MODEL_PIECE_MISSING);   /* (B+C has 2 triangles now; the other pieces of 4 are 4.5 units off) */
    CHECK(model_piece_find(NULL, &nm[2], 1.0f, &at) == MODEL_PIECE_MISSING && at == -1);
    model_pieces_free(&p5), model_pieces_free(&p4), model_pieces_free(&p3), model_pieces_free(&p2), model_pieces_free(&p);
    model_pieces_free(&p);   /* (twice: safe) */
    model_mesh_free(&m5), model_mesh_free(&m4), model_mesh_free(&m3), model_mesh_free(&m2), model_mesh_free(&m);
    /* a mesh with no triangle has no piece; a triangle with no area is a piece with its vertices' mean */
    ModelMesh none = make(NULL, 0, NULL, 0);
    CHECK(model_mesh_pieces(&none, &p) && p.count == 0 && !model_mesh_pieces(NULL, &p));
    model_pieces_free(&p);
    const float line[] = {0, 0, 0, 3, 0, 0, 6, 0, 0};
    const uint32_t lt[] = {0, 1, 2};
    ModelMesh flat = make(line, 3, lt, 1);
    CHECK(model_mesh_pieces(&flat, &p) && p.count == 1 && NEAR(p.piece[0].centre[0], 3) && NEAR(p.piece[0].area, 0));
    model_piece_unit_normal(&p.piece[0], u);
    CHECK(u[0] == 0 && u[1] == 0 && u[2] == 0);
    model_pieces_free(&p);
    model_mesh_free(&flat);
}

static void placed(void) {
    /* THE WATER OF THE GATE: a unit plane (y = 0, -1..1 on x and z) scaled 11.46 x 0.2 x 1.45 over a floor at y = 0; moved to (3, 5, -2) */
    const float pos[] = {-1, 0, -1, 1, 0, -1, 1, 0, 1, -1, 0, 1};
    const uint32_t tri[] = {0, 2, 1, 0, 3, 2};   /* counter-clockwise seen from +y */
    ModelMesh m = make(pos, 4, tri, 2);
    ModelPieces p;
    CHECK(model_mesh_pieces(&m, &p) && p.count == 1);
    const float sx = 11.46f, sy = 0.2f, sz = 1.45f;
    const float xf[12] = {sx, 0, 0, 3, 0, sy, 0, 5, 0, 0, sz, -2};
    ModelMeshHit h;
    const float down[3] = {0, -1, 0};
    float o[3] = {3 + 5.0f, 20, -2 + 1.0f};   /* inside the scaled plane (x within 11.46, z within 1.45), not inside the unscaled one */
    CHECK(model_mesh_ray(&m, &p, xf, o, down, &h) && NEAR(h.t, 15) && NEAR(h.point[1], 5) && NEAR(h.point[0], 8) && NEAR(h.point[2], -1));
    o[0] = 3 + 12.0f;
    CHECK(!model_mesh_ray(&m, &p, xf, o, down, &h));   /* beyond the scaled edge (5.73) */
    CHECK(NEAR(p.piece[0].area, 4) && NEAR(model_piece_placed_area(&m, &p, 0, NULL), 4));
    CHECK(NEAR(model_piece_placed_area(&m, &p, 0, xf), 4.0 * sx * sz));   /* the placed area: 66.47 m2, not 4 */
    float n[3];
    float up[3];
    model_piece_unit_normal(&p.piece[0], up);
    model_placed_normal(xf, up, n);
    CHECK(NEAR(n[0], 0) && NEAR(n[1], 1) && NEAR(n[2], 0));
    /* a rotated and scaled box: the 45 degree face (normal (1,1,0)/sqrt 2 in the model) under scale (1, 4, 1) is steeper: normal (4,1,0)/sqrt 17 */
    const float sc[12] = {1, 0, 0, 0, 0, 4, 0, 0, 0, 0, 1, 0};
    const float diag[3] = {0.70710678f, 0.70710678f, 0};
    model_placed_normal(sc, diag, n);
    CHECK(NEAR(n[0], 4 / sqrt(17.0)) && NEAR(n[1], 1 / sqrt(17.0)) && NEAR(n[2], 0));
    /* a quarter turn about z under scale (2, 3, 1): the matrix is [0 -3 0; 2 0 0; 0 0 1] (rotation times scale); a +x face of the model turns to +y */
    const float rs[12] = {0, -3, 0, 0, 2, 0, 0, 0, 0, 0, 1, 0};
    const float ex[3] = {1, 0, 0};
    model_placed_normal(rs, ex, n);
    CHECK(NEAR(n[0], 0) && NEAR(n[1], 1) && NEAR(n[2], 0));
    model_pieces_free(&p);
    model_mesh_free(&m);
}

static void math(void) {
    rays();
    placed();
    nearest();
    decimate();
    pieces();
    CHECK(!strcmp(model_mesh_format_name(0x1505), "float16 x4") && !model_mesh_format_name(0x1234)[0]);
}

/* ---- the cache, on a RomFS folder made by the test: Model/Cache.Big (shapes of 40, 80, 120 and 160 triangles) */

static void cache(void) {
    char why[300];
    ModelMeshCache *c = model_mesh_cache_new(0);
    const ModelMeshEntry *e0 = model_mesh_cache_get(c, "Cache", "Big", 0, 0, why, sizeof why);
    CHECK(e0 && e0->mesh.tri_count == 40 && !e0->pieces);
    CHECK(model_mesh_cache_count(c) == 1);   /* (alone, over a cap of 0: kept until the next get) */
    const uint64_t b0 = e0->mesh.bytes;
    CHECK(model_mesh_cache_bytes(c) == b0);
    ((ModelMeshEntry *)e0)->mesh.lod_count = 77;   /* (a mark: a hit gives the same entry back, a new load a fresh one) */
    const ModelMeshEntry *e1 = model_mesh_cache_get(c, "Cache", "Big", 1, 0, why, sizeof why);
    CHECK(e1 && e1->mesh.tri_count == 80 && model_mesh_cache_count(c) == 1);   /* the first went: the cap is 0 */
    model_mesh_cache_free_all(c);

    c = model_mesh_cache_new(0);
    /* a cap of the first three and a half... measured: load all four with an unlimited cap to know their sizes */
    ModelMeshCache *big = model_mesh_cache_new(1ull << 40);
    uint64_t sz[4];
    for (int i = 0; i < 4; i++) {
        const ModelMeshEntry *e = model_mesh_cache_get(big, "Cache", "Big", i, 0, why, sizeof why);
        CHECK(e && e->mesh.tri_count == 40u * (unsigned)(i + 1));
        sz[i] = e ? e->mesh.bytes : 0;
    }
    CHECK(model_mesh_cache_count(big) == 4 && model_mesh_cache_bytes(big) == sz[0] + sz[1] + sz[2] + sz[3]);
    model_mesh_cache_free_all(big);
    model_mesh_cache_free_all(c);
    /* the cap holds shapes 0, 1 and 2 (and not the 3 of them with 3): sz0 + sz1 + sz2 + 10 */
    c = model_mesh_cache_new(sz[0] + sz[1] + sz[2] + 10);
    const ModelMeshEntry *a = model_mesh_cache_get(c, "Cache", "Big", 0, 0, why, sizeof why);
    CHECK(a);
    ((ModelMeshEntry *)a)->mesh.lod_count = 71;
    const ModelMeshEntry *b = model_mesh_cache_get(c, "Cache", "Big", 1, 0, why, sizeof why);
    CHECK(b);
    ((ModelMeshEntry *)b)->mesh.lod_count = 72;
    const ModelMeshEntry *d = model_mesh_cache_get(c, "Cache", "Big", 2, 0, why, sizeof why);
    CHECK(d && model_mesh_cache_count(c) == 3 && model_mesh_cache_bytes(c) == sz[0] + sz[1] + sz[2]);
    ((ModelMeshEntry *)d)->mesh.lod_count = 73;
    /* use 0 (the least recently used is now 1), then add 3: 1 goes (and 2 as well if the cap needs it: 0 + 2 + 3 > cap) */
    CHECK(model_mesh_cache_get(c, "Cache", "Big", 0, 0, why, sizeof why) == a && a->mesh.lod_count == 71);
    const ModelMeshEntry *f = model_mesh_cache_get(c, "Cache", "Big", 3, 0, why, sizeof why);
    CHECK(f && model_mesh_cache_bytes(c) <= sz[0] + sz[1] + sz[2] + 10);
    CHECK(model_mesh_cache_bytes(c) == sz[0] + sz[2] + sz[3] || model_mesh_cache_bytes(c) == sz[0] + sz[3]);   /* 1 is gone; 2 too when the three do not fit */
    CHECK(model_mesh_cache_get(c, "Cache", "Big", 0, 0, why, sizeof why)->mesh.lod_count == 71);   /* the recently used stayed */
    const ModelMeshEntry *again = model_mesh_cache_get(c, "Cache", "Big", 1, 0, why, sizeof why);
    CHECK(again && again->mesh.lod_count != 72 && again->mesh.tri_count == 80);   /* 1 was loaded again, fresh */
    CHECK(model_mesh_cache_bytes(c) <= sz[0] + sz[1] + sz[2] + 10 || model_mesh_cache_count(c) == 1);
    /* pieces: made once, kept, counted in the bytes */
    const uint64_t before = model_mesh_cache_bytes(c);
    const ModelPieces *pc = model_mesh_cache_pieces(c, again);
    CHECK(pc && pc->count >= 1 && again->pieces == pc && model_mesh_cache_pieces(c, again) == pc && model_mesh_cache_bytes(c) > before);
    CHECK(!model_mesh_cache_pieces(c, NULL) && !model_mesh_cache_get(c, "Cache", "Nope", 0, 0, why, sizeof why) && strstr(why, "not there"));
    CHECK(!model_mesh_cache_get(c, "Cache", "Big", 9, 0, why, sizeof why) && why[0]);   /* no such shape */
    CHECK(!model_mesh_cache_get(c, "Cache", "Big", 4, 0, why, sizeof why) && strstr(why, "no shape"));
    CHECK(!model_mesh_cache_get(NULL, "Cache", "Big", 0, 0, why, sizeof why) && !model_mesh_cache_get(c, "../x", "Big", 0, 0, why, sizeof why) && why[0]);
    model_mesh_cache_free_all(c);
    model_mesh_cache_free_all(NULL);
    /* the whole load from the file layer */
    ModelMesh mesh;
    CHECK(model_mesh_load("Cache", "Big", 1, 0, &mesh, why, sizeof why) && mesh.tri_count == 80 && mesh.vertex_count == 82);
    model_mesh_free(&mesh);
    CHECK(!model_mesh_load("Cache", "Nope", 0, 0, &mesh, why, sizeof why) && strstr(why, "not there") && !mesh.pos);
    CHECK(!model_mesh_load("Cache", "Big", 99, 0, &mesh, why, sizeof why) && strstr(why, "no shape 99"));
    CHECK(!model_mesh_load("Cache", "Bad", 0, 0, &mesh, why, sizeof why) && why[0]);
    CHECK(!model_mesh_from_bytes(NULL, 0, NULL, 0, 0, &mesh, why, sizeof why) && !model_mesh_from_bytes(NULL, 0, NULL, 0, 0, NULL, NULL, 0));
}

static void names(void) {
    char node[64];
    CHECK(model_shape_node("Snack_B_14__Mt_Glass", "Mt_Glass", node, sizeof node) == MODEL_NODE_CLEAN && !strcmp(node, "Snack_B_14"));
    CHECK(model_shape_node("Geometry___Mt_W", "Mt_W", node, sizeof node) == MODEL_NODE_CLEAN && !strcmp(node, "Geometry_"));
    CHECK(model_shape_node("a__b", "b", node, sizeof node) == MODEL_NODE_CLEAN && !strcmp(node, "a"));
    CHECK(model_shape_node("__Mt", "Mt", node, sizeof node) == MODEL_NODE_CLEAN && !node[0]);
    CHECK(model_shape_node("Mt_X", "Mt_X", node, sizeof node) == MODEL_NODE_NONE && !node[0]);
    CHECK(model_shape_node("Foliage", "Mt_X", node, sizeof node) == MODEL_NODE_WHOLE && !strcmp(node, "Foliage"));
    CHECK(model_shape_node("_Mt", "Mt", node, sizeof node) == MODEL_NODE_WHOLE && !strcmp(node, "_Mt"));   /* one underscore is not the separator */
    CHECK(model_shape_node("x__Other", "Mt", node, sizeof node) == MODEL_NODE_WHOLE && !strcmp(node, "x__Other"));
    CHECK(model_shape_node("Snack_B_14__Mt_Glass", "Mt_Glass", node, 5) == MODEL_NODE_CLEAN && !strcmp(node, "Snac"));   /* cut to fit */
    CHECK(model_shape_node("n", NULL, node, sizeof node) == MODEL_NODE_WHOLE && !strcmp(node, "n") && model_shape_node(NULL, NULL, node, sizeof node) == MODEL_NODE_NONE);
    CHECK(model_shape_node("n__m", "m", NULL, 0) == MODEL_NODE_CLEAN);
    const char *generic[] = {"", "polySurface12", "pCube3_4", "group9_group5_pPlane15", "Mesh_4", "ModelParts9", "LoadGeo2_1", "Displaced_Model_3", "low1", "Geometry_", "_7",
                             "owl_geometry_roomgenerator3_2", "owl_geometry_applyfixcolor1_1", "WaterFallMaker_B_1_2", "Splitted_Pieces_5", "pasted"};
    const char *meaningful[] = {"Snack_B_14", "Body", "Eye_Inner_L", "Wall3", "Teeth_Under", "group332_p_Bridge_A_Front_stoneA_b_low1", "Wood1_low1", "design_Low2_group1504_UV6", "polySurfaceXtra"};
    for (size_t i = 0; i < sizeof generic / sizeof *generic; i++) { if (!model_node_is_generic(generic[i])) printf("not generic: %s\n", generic[i]); CHECK(model_node_is_generic(generic[i])); }
    for (size_t i = 0; i < sizeof meaningful / sizeof *meaningful; i++) CHECK(!model_node_is_generic(meaningful[i]));
    CHECK(model_node_is_generic(NULL));
    const char *sn[] = {"A__M1", "B__M2", "A__M3", "polySurface1__M4", "Mx"};
    const char *mn[] = {"M1", "M2", "M3", "M4", "Q"};
    ModelNodeGroups g;
    CHECK(model_node_groups(sn, mn, 5, &g) && g.count == 4 && g.meaningful == 3);
    CHECK(!strcmp(g.group[0].node, "A") && g.group[0].count == 2 && g.group[0].shape[0] == 0 && g.group[0].shape[1] == 2 && !g.group[0].generic);
    CHECK(!strcmp(g.group[1].node, "B") && g.group[1].count == 1 && g.group[1].shape[0] == 1);
    CHECK(!strcmp(g.group[2].node, "Mx") && g.group[2].shape[0] == 4);
    CHECK(!strcmp(g.group[3].node, "polySurface1") && g.group[3].generic && g.group[3].shape[0] == 3);
    /* the same shapes listed the other way round: the same groups in the same order, the shapes' numbers following */
    const char *rs[] = {"Mx", "polySurface1__M4", "A__M3", "B__M2", "A__M1"};
    const char *rm[] = {"Q", "M4", "M3", "M2", "M1"};
    ModelNodeGroups r;
    CHECK(model_node_groups(rs, rm, 5, &r) && r.count == 4);
    for (int i = 0; i < 4; i++) CHECK(!strcmp(r.group[i].node, g.group[i].node) && r.group[i].count == g.group[i].count);
    CHECK(r.group[0].shape[0] == 2 && r.group[0].shape[1] == 4 && r.group[3].shape[0] == 1);
    model_node_groups_free(&r);
    model_node_groups_free(&g);
    model_node_groups_free(&g);
    CHECK(model_node_groups(NULL, NULL, 0, &g) && g.count == 0 && !model_node_groups(NULL, NULL, 0, NULL));
    CHECK(model_node_groups(sn, NULL, 2, &g) && g.count == 2);   /* (no material names: the whole names are the nodes) */
    model_node_groups_free(&g);
}

static ModelMaterial mat(const char *archive, int blend, const ModelRenderInfo *ri, int nri, const ModelOption *op, int nop, int emsamp, int emopt) {
    ModelMaterial m;
    memset(&m, 0, sizeof m);
    m.name = "Mt_X", m.archive = archive, m.shading_model = "model", m.blend = blend, m.render = ri, m.render_count = nri, m.options = op, m.option_count = nop;
    m.emission_samplers = emsamp, m.emission_option = emopt;
    return m;
}

static void classes(void) {
    const ModelRenderInfo dyn[] = {{"gsys_dynamic_depth_shadow_only", "1"}, {"gsys_pass", "xlu_water"}}, sta[] = {{"gsys_static_depth_shadow_only", "1"}};
    const ModelRenderInfo off[] = {{"gsys_dynamic_depth_shadow_only", "0"}, {"gsys_static_depth_shadow_only", "0"}, {"gsys_cube_map_only", "0"}, {"gsys_pass", "no_setting"}};
    const ModelRenderInfo cube[] = {{"gsys_cube_map_only", "1"}}, wpass[] = {{"gsys_pass", "xlu_water"}}, seal[] = {{"gsys_pass", "seal"}};
    const ModelOption wopt[] = {{"o_water_type", "1", 0}}, vopt[] = {{"o_water_volume", "1", 0}}, emopt[] = {{"ns_enable_emission", "1", 1}};
    ModelMaterial m = mat("Model", MODEL_OPAQUE, dyn, 2, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_SHADOW_ONLY);   /* before water, though the pass says water */
    m = mat("Model", MODEL_BLENDED, sta, 1, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_SHADOW_ONLY);
    m = mat("Model", MODEL_OPAQUE, off, 4, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_SOLID);   /* the flags at 0 do not count */
    m = mat("Model", MODEL_CUTOUT, cube, 1, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_CAPTURE_ONLY);
    m = mat("Foliage", MODEL_CUTOUT, NULL, 0, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_SPECIAL);
    m = mat("", MODEL_OPAQUE, NULL, 0, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_SOLID);   /* (a material with no shader info) */
    m = mat("Model", MODEL_BLENDED, wpass, 1, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_WATER);
    m = mat("Model", MODEL_OPAQUE, NULL, 0, wopt, 1, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_WATER);
    m = mat("Model", MODEL_OPAQUE, NULL, 0, vopt, 1, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_WATER);
    m = mat("Model", MODEL_BLENDED, seal, 1, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_DECAL);
    m = mat("Model", MODEL_BLENDED, NULL, 0, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_TRANSLUCENT);
    m = mat("Model", MODEL_CUTOUT, NULL, 0, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_CUTOUT);
    m = mat("Model", MODEL_OPAQUE, NULL, 0, NULL, 0, 0, -1);
    CHECK(model_material_class(&m) == MODEL_MAT_SOLID && !model_material_is_emissive(&m) && model_material_class(NULL) == MODEL_MAT_SOLID);
    m = mat("Model", MODEL_OPAQUE, NULL, 0, emopt, 1, 0, 1);
    CHECK(model_material_is_emissive(&m) && model_material_class(&m) == MODEL_MAT_SOLID);   /* emission is not a class */
    m = mat("Model", MODEL_OPAQUE, NULL, 0, NULL, 0, 2, -1);
    CHECK(model_material_is_emissive(&m) && !model_material_is_emissive(NULL));
    CHECK(!strcmp(model_material_class_name(MODEL_MAT_SHADOW_ONLY), "shadow-only") && !strcmp(model_material_class_name(MODEL_MAT_SOLID), "solid") && !model_material_class_name(8)[0] && !model_material_class_name(-1)[0]);
    /* objects */
    CHECK(model_object_class("Land_Village_House_A_01", 1) == MODEL_OBJ_SCENERY);
    CHECK(model_object_class("Land_Town_Airwall_A", 0) == MODEL_OBJ_AREA);
    CHECK(model_object_class("Land_Fire_00", 0) == MODEL_OBJ_LOGIC);
    CHECK(model_object_class("Enemy_Moblin", 1) == MODEL_OBJ_ENEMY && model_object_class("Enemy_Spawner", 0) == MODEL_OBJ_LOGIC);
    CHECK(model_object_class("Npc_Rauru", 1) == MODEL_OBJ_CHARACTER && model_object_class("NPC_Old", 1) == MODEL_OBJ_CHARACTER && model_object_class("Animal_Cow", 1) == MODEL_OBJ_CHARACTER);
    CHECK(model_object_class("Obj_Chest_A", 1) == MODEL_OBJ_PROP && model_object_class("FldObj_Rock", 1) == MODEL_OBJ_PROP && model_object_class("Shop_Board", 1) == MODEL_OBJ_PROP);
    CHECK(model_object_class("Obj_AreaLike", 1) == MODEL_OBJ_PROP);   /* a model is drawn: the logic words are not read */
    CHECK(model_object_class("EftLoc_Smoke", 0) == MODEL_OBJ_EFFECT && model_object_class("Eftloc_Smoke", 0) == MODEL_OBJ_EFFECT);
    CHECK(model_object_class("SoundLocator", 0) == MODEL_OBJ_SOUND && model_object_class("BGM_Field", 0) == MODEL_OBJ_SOUND && model_object_class("AreaBgmOverrideActor", 0) == MODEL_OBJ_SOUND);
    CHECK(model_object_class("CameraChangeAreaBox", 0) == MODEL_OBJ_CAMERA && model_object_class("CameraAnchor", 0) == MODEL_OBJ_CAMERA);
    CHECK(model_object_class("DestinationAnchor", 0) == MODEL_OBJ_ANCHOR && model_object_class("StartPos", 0) == MODEL_OBJ_ANCHOR && model_object_class("EventAnchorX", 0) == MODEL_OBJ_ANCHOR);
    CHECK(model_object_class("EventRequestActor", 0) == MODEL_OBJ_EVENT && model_object_class("LookAttentionActor", 0) == MODEL_OBJ_EVENT && model_object_class("InterestSpotActor", 0) == MODEL_OBJ_EVENT);
    CHECK(model_object_class("VolumeFogArea", 0) == MODEL_OBJ_AREA && model_object_class("AirWallEnemy", 0) == MODEL_OBJ_AREA && model_object_class("ForbidHorseToEnterAreaBox", 0) == MODEL_OBJ_AREA && model_object_class("AreaCulling", 0) == MODEL_OBJ_AREA);
    CHECK(model_object_class("RollingRockSpawnActor", 0) == MODEL_OBJ_LOGIC && model_object_class("", 0) == MODEL_OBJ_LOGIC && model_object_class(NULL, 1) == MODEL_OBJ_LOGIC);
    CHECK(model_object_class_is_drawn(MODEL_OBJ_PROP) && model_object_class_is_drawn(MODEL_OBJ_SCENERY) && !model_object_class_is_drawn(MODEL_OBJ_AREA) && !model_object_class_is_drawn(MODEL_OBJ_EFFECT));
    CHECK(!strcmp(model_object_class_name(MODEL_OBJ_LOGIC), "logic") && !strcmp(model_object_class_name(MODEL_OBJ_SCENERY), "scenery") && !model_object_class_name(11)[0]);
}

static void lodask(const char *path) {
    size_t n;
    uint8_t *d = slurp(path, &n);
    char why[300];
    ModelFile *m = model_load_bytes(d, n, why, sizeof why);
    CHECK(m);
    const int ask[] = {-5, 0, 1, 2, 3, 99};
    for (size_t k = 0; m && k < sizeof ask / sizeof *ask; k++) {
        ModelMesh mesh;
        CHECK(model_mesh_from_bytes(d, n, m, 0, ask[k], &mesh, why, sizeof why));
        printf("ask %d -> lod %d of %d, %u triangles\n", ask[k], mesh.lod, mesh.lod_count, mesh.tri_count);
        model_mesh_free(&mesh);
    }
    model_free(m);
    free(d);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    hos_romfs_dir = argv[1];
    if (!strcmp(argv[2], "dump")) dump(argv[3]);
    else if (!strcmp(argv[2], "cuts")) cuts(argv[3]);
    else if (!strcmp(argv[2], "words")) words(argv[3]);
    else if (!strcmp(argv[2], "lods")) lodask(argv[3]);
    else if (!strcmp(argv[2], "math")) math();
    else if (!strcmp(argv[2], "names")) names();
    else if (!strcmp(argv[2], "classes")) classes();
    else if (!strcmp(argv[2], "cache")) cache();
    model_cache_free();
    model_mesh_cache_free();
    if (!failed) puts("ok");
    return failed;
}
"""


# ---- the container files for the cache

def sarc(files):
    names = b""
    off = {}
    for n in files:
        off[n] = len(names)
        names += n.encode() + b"\0"
        names += bytes(-len(names) % 4)
    sfat = b"SFAT" + struct.pack("<HHI", 12, len(files), 0x65)
    data, nodes = b"", b""
    for n, body in files.items():
        start = len(data)
        data += body + bytes(-len(body) % 4)
        nodes += struct.pack("<IIII", 0, 0x01000000 | (off[n] // 4), start, start + len(body))
    sfnt = b"SFNT" + struct.pack("<HH", 8, 0) + names
    data_at = 0x14 + len(sfat) + len(nodes) + len(sfnt)
    data_at += -data_at % 8
    head = b"SARC" + struct.pack("<H", 0x14) + b"\xff\xfe" + struct.pack("<IIHH", data_at + len(data), data_at, 0x100, 0)
    out = head + sfat + nodes + sfnt
    return out + b"\0" * (data_at - len(out)) + data


def frame(data, dictionary=None):
    d = zstandard.ZstdCompressionDict(dictionary, dict_type=zstandard.DICT_TYPE_RAWCONTENT) if dictionary else None
    return zstandard.ZstdCompressor(level=3, dict_data=d, write_checksum=True).compress(data)


def strip_model(n_tris):
    """a shape of a strip of n_tris triangles (i, i + 1, i + 2) over n_tris + 2 points"""
    pts = [(i * 0.5, (i % 3) * 0.25, 0.0) for i in range(n_tris + 2)]
    return pts, [v for i in range(n_tris) for v in (i, i + 1, i + 2)]


def make_rom(base):
    rom = base / "rom"
    dictionary = (b"the zs dictionary of this test " + bytes(range(200))) * 4
    shapes, vbs = [], []
    for k in range(4):
        pts, idx = strip_model(40 * (k + 1))
        vbs.append(vb_of(0x1805, pts))
        shapes.append(dict(vb=k, meshes=[dict(prim=3, ifmt=2, idx=idx)]))
    big = build([BONE], vbs, shapes)
    zsdic = sarc({"zs.zsdic": dictionary, "bkprb.zsdic": b"x" * 40, "bcett.byml.zsdic": b"y" * 40, "pack.zsdic": b"z" * 40})
    files = {"Pack/ZsDic.pack.zs": frame(zsdic), "Model/Cache.Big.bfres.zs": frame(big, dictionary), "Model/Cache.Bad.bfres.zs": b"not a frame"}
    for rel, data in files.items():
        p = rom / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    return rom


# ---- the cases

def parse_dump(text):
    out, cur = {}, None
    for line in text.replace("\r\n", "\n").split("\n"):
        t = line.split()
        if not t:
            continue
        if t[0] == "S":
            key = (int(t[1]), int(t[3]))
            if t[4] == "OK":
                cur = out[key] = dict(ok=True, lod=int(t[6]), lods=int(t[8]), pose=int(t[10]), fmt=int(t[12], 16), verts=int(t[14]), tris=int(t[16]), P=[], T=[], B=None)
            else:
                rest = line.split("REFUSED ", 1)[1]
                cur = out[key] = dict(ok=False, reason=int(rest.split()[0]), why=rest.split(" ", 1)[1] if " " in rest else "")
        elif t[0] == "P":
            cur["P"].append(tuple(float(x) for x in t[1:4]))
        elif t[0] == "T":
            cur["T"].append(tuple(int(x) for x in t[1:4]))
        elif t[0] == "B":
            cur["B"] = [float(x) for x in t[1:7]], [float(x) for x in t[8:14]]
        elif t[0] == "FACTS":
            out["facts"] = line
    return out


def close(a, b, tol=1e-4):
    return len(a) == len(b) and all(abs(x - y) <= tol for x, y in zip(a, b))


POINTS = [(0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.5, 0.25, 1.0), (0.75, -0.5, 0.125), (0.25, 0.5, -1.0)]
SNORM_POINTS = [(-1.0, 0.5, 0.25), (0.0, -0.5, 1.0), (0.75, 0.125, -0.25), (-0.5, -1.0, 0.0), (1.0, 1.0, 1.0), (0.1, -0.2, 0.3)]
TRIS = [0, 1, 2, 3, 4, 5, 2, 1, 4]   # 9 indices: vertices 0 to 5 all used


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    cc = a.cc
    if shutil.which(cc) is None and shutil.which("clang"):
        cc = "clang"
    extra = {"creationflags": subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS} if os.name == "nt" else {}
    with tempfile.TemporaryDirectory(prefix="model-mesh-") as tmp:
        base = Path(tmp).resolve()
        src, exe = base / "mesh_test.c", base / ("mesh_test.exe" if os.name == "nt" else "mesh_test")
        src.write_text(HARNESS, encoding="utf-8")
        objs = []
        for z in ZSTD_FILES:
            o = base / (Path(z).stem + ".o")
            r = subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(ZSTD), str(ZSTD / z), "-o", str(o)], **extra)
            if r.returncode:
                raise SystemExit("zstd did not compile")
            objs.append(str(o))
        sources = [str(HOST / f) for f in ("oot_model_mesh.c", "oot_model_class.c", "oot_model.c", "oot_romfs.c", "oot_heart_containers.c")]
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-DHEART_CONTAINERS_NO_GAME", "-I", str(HOST), "-I", str(ZSTD)]
        built = subprocess.run([cc] + flags + ["-fsanitize=address,undefined", "-g", str(src)] + sources + objs + ["-lm", "-o", str(exe)], capture_output=True, text=True, **extra)
        sanitized = built.returncode == 0
        if not sanitized:
            built = subprocess.run([cc] + flags + [str(src)] + sources + objs + ["-lm", "-o", str(exe)], capture_output=True, text=True, **extra)
            if built.returncode:
                print(built.stderr)
                raise SystemExit("the mesh reader did not compile: see the compiler's output above")
        rom = make_rom(base)

        def run(*args, check=True):
            r = subprocess.run([str(exe), str(rom)] + [str(x) for x in args], capture_output=True, text=True, **extra)
            if check and (r.returncode or not r.stdout.rstrip().endswith("ok")):
                print(r.stdout, r.stderr)
                raise SystemExit("the mesh check failed (%s)" % " ".join(str(x) for x in args))
            return r.stdout

        def dump(model):
            path = base / "m.bin"
            path.write_bytes(model)
            return parse_dump(run("dump", path))

        # the decoder of every format, as stored and in the model's space
        for fmt in FORMAT_WIDTH:
            pts = SNORM_POINTS if fmt in (0x1502, 0x0B02, 0x0E02) else POINTS if fmt in (0x1805, 0x1905, 0x1505) else [(abs(x), abs(y), abs(z)) for x, y, z in SNORM_POINTS]
            for offset, pad in ((0, b""), (4, b"xx")):
                vb = vb_of(fmt, pts, offset=offset, pad=pad)
                got = dump(build([BONE], [vb], [dict(vb=0, infl=1, meshes=[dict(prim=3, ifmt=1, idx=TRIS)])]))[(0, 0)]
                assert got["ok"] and got["fmt"] == fmt and got["pose"] == 1 and got["verts"] == 6 and got["tris"] == 3, (hex(fmt), got)
                for k, v in enumerate(vb["data"][i * vb["stride"] + offset:] for i in range(6)):
                    want = unpack_position(fmt, v)
                    assert close(got["P"][k], want, 2e-5), (hex(fmt), k, got["P"][k], want)
                assert got["T"] == [(0, 1, 2), (3, 4, 5), (2, 1, 4)], got["T"]
        # a format not known is a refusal that names it; so are the other things the files could say wrong
        vb = vb_of(0x1805, POINTS)
        shape = dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=TRIS)])
        bad = dict(vb, attrs=[("_n0", 0x0E02, 12, 0), ("_p0", 0x1234, 0, 0)])
        assert "0x1234" in dump(build([BONE], [bad], [shape]))[(0, 0)]["why"]
        assert "no _p0" in dump(build([BONE], [dict(vb, attrs=[("_n0", 0x0E02, 12, 0)])], [shape]))[(0, 0)]["why"]
        assert "buffer 1" in dump(build([BONE], [dict(vb, attrs=[("_p0", 0x1805, 0, 1)])], [shape]))[(0, 0)]["why"]
        got = dump(build([BONE], [dict(vb, stride=8)], [shape]))
        assert "do not fit the stride" in got[(0, 0)]["why"], got
        assert "do not fit the stride" in dump(build([BONE], [dict(vb, size=20)], [shape]))[(0, 0)]["why"]
        assert "primitive type is 5" in dump(build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=5, ifmt=1, idx=TRIS)])]))[(0, 0)]["why"]
        assert "whole number of triangles" in dump(build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=TRIS[:8])])]))[(0, 0)]["why"]
        assert "past the 6 vertices" in dump(build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=[0, 1, 6])])]))[(0, 0)]["why"]
        assert "past the 6 vertices" in dump(build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=[0, 1, 2], first=4)])]))[(0, 0)]["why"]
        nan = vb_of(0x1505, POINTS)
        nan["data"] = nan["data"][:12] + b"\x00\x7e" + nan["data"][14:]   # (the second vertex's x: a half NaN)
        assert "not a finite number" in dump(build([BONE], [nan], [shape]))[(0, 0)]["why"]
        g = dump(build([BONE], [vb], [dict(shape, flags=0x12)]))[(0, 0)]   # (flagged as meshlets, with an ordinary mesh record: not a meshlet record)
        assert not g["ok"] and g["reason"] in (5, 6) and g["why"], g
        assert dump(build([BONE], [vb], [dict(vb=0, meshes=[])]))[(0, 0)]["why"].count("no levels") == 1
        # an empty level is a mesh with nothing in it
        got = dump(build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=[])])]))[(0, 0)]
        assert got["ok"] and got["verts"] == 0 and got["tris"] == 0
        # the index formats and the first vertex: only the vertices used are kept, in the order of their first use
        for ifmt in (0, 1, 2):
            got = dump(build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=ifmt, idx=[2, 1, 0, 1, 2, 0])])]))[(0, 0)]
            assert got["ok"] and got["verts"] == 3 and got["T"] == [(0, 1, 2), (1, 0, 2)], (ifmt, got)
            assert close(got["P"][0], POINTS[2]) and close(got["P"][2], POINTS[0])
        got = dump(build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=[0, 3, 1, 3, 2, 0], first=2)])]))[(0, 0)]
        assert got["verts"] == 4 and got["T"] == [(0, 1, 2), (1, 3, 0)] and close(got["P"][0], POINTS[2]) and close(got["P"][1], POINTS[5]) and close(got["P"][2], POINTS[3]) and close(got["P"][3], POINTS[4]), got
        # the pose: a shape on a bone is put in the model's space by the bone's rest pose; one influence and several are as stored
        child = ("Child", 0, (2.0, 1.0, 1.0), (0.0, 0.0, math.pi / 2), (1.0, 2.0, 3.0))
        root = ("Root", -1, (1.0, 1.0, 1.0), (0.1, -0.2, 0.3), (0.5, 0.0, -1.0))
        bones = [root, child]
        world = bone_world(root)
        wc = [[sum(world[i][k] * bone_world(("c", 0, child[2], child[3], (0, 0, 0)))[k][j] for k in range(3)) for j in range(3)] + [sum(world[i][k] * child[4][k] for k in range(3)) + world[i][3]] for i in range(3)]
        box = ((0.5, 0.5, 0.5), (0.5, 0.5, 0.5))
        shapes = [dict(vb=0, bone=b, infl=i, meshes=[dict(prim=3, ifmt=1, idx=TRIS)], box=box) for b, i in ((1, 0), (1, 1), (1, 2), (0, 0))]
        got = dump(build(bones, [vb], shapes))
        for k, (pose, mat) in enumerate(((0, wc), (1, None), (2, None), (0, world))):
            g = got[(k, 0)]
            assert g["pose"] == pose, g
            for j in range(6):
                want = apply_pose(mat, POINTS[j]) if mat else POINTS[j]
                assert close(g["P"][j], want, 1e-4), (k, j, g["P"][j], want)
            assert close(g["B"][1][:3], [min(p[i] for p in POINTS) for i in range(3)]) and close(g["B"][1][3:], [max(p[i] for p in POINTS) for i in range(3)])   # (the local bounds: as stored)
        # the levels of detail: asking for a coarser one than there is gives the coarsest, a negative one the finest
        lods = build([BONE], [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=TRIS), dict(prim=3, ifmt=1, idx=TRIS[:6]), dict(prim=3, ifmt=1, idx=TRIS[:3])])])
        path = base / "lods.bin"
        path.write_bytes(lods)
        text = run("lods", path)
        want = ["ask -5 -> lod 0 of 3, 3 triangles", "ask 0 -> lod 0 of 3, 3 triangles", "ask 1 -> lod 1 of 3, 2 triangles", "ask 2 -> lod 2 of 3, 1 triangles",
                "ask 3 -> lod 2 of 3, 1 triangles", "ask 99 -> lod 2 of 3, 1 triangles"]
        assert text.replace("\r\n", "\n").split("\n")[:6] == want, text
        # meshlet shapes: clusters with bit-packed vertices; positions from an origin and a step, levels of detail, the three poses, the reasons
        m0 = dict(base=(10, 20, 30), widths=(5, 4, 3), verts=[(0, 0, 0), (31, 0, 0), (31, 15, 7), (0, 15, 7)], tris=[(0, 1, 2), (0, 2, 3)])
        m1 = dict(base=(0, 1, 2), widths=(3, 3, 3), verts=[(1, 2, 3), (4, 5, 6), (7, 0, 1)], tris=[(0, 1, 2)], extra_bits=0)
        m2 = dict(base=(100, 100, 100), widths=(2, 2, 2), verts=[(0, 0, 0), (1, 1, 1), (2, 2, 2), (3, 3, 3), (0, 3, 0)], tris=[(0, 1, 4), (2, 3, 4), (4, 3, 2)], extra_bits=3)
        for flags in (0, 0x2000 | 0x400, 0x10000 | 0x2000 | 0x400 | 0x800):   # (the meshlet record's size follows the buffer's flags: 40, 56, 72)
            ml = dict(origin=(-1.0, 2.0, 0.5), step=0.5, flags=flags, levels=[[m0, m1], [m2]])
            ext = ((-1, 2, 0), (1, 1, 1))
            mshapes = [dict(vb=0, bone=1, infl=0, flags=0x12, meshes=[], meshlet=ml, box=ext), dict(vb=0, bone=1, infl=1, flags=0x12, meshes=[], meshlet=ml, box=ext),
                       dict(vb=0, bone=1, infl=2, flags=0x12, meshes=[], meshlet=ml, box=ext)]
            got = dump(build(bones, [vb], mshapes))
            for k, (pose, mat) in enumerate(((0, wc), (1, None), (2, None))):
                for ask in (0, 1, 2):
                    g = got[(k, ask)]
                    want_lod = min(ask, 1)
                    P, T = meshlet_expected(ml, ask)
                    assert g["ok"] and g["lod"] == want_lod and g["lods"] == 2 and g["pose"] == pose and g["fmt"] == 0x4D4C, (flags, k, ask, g)
                    assert g["verts"] == len(P) and g["tris"] == len(T) and g["T"] == T, (flags, k, ask, g["T"], T)
                    for j in range(len(P)):
                        assert close(g["P"][j], apply_pose(mat, P[j]) if mat else P[j], 1e-4), (flags, k, ask, j, g["P"][j], P[j])
                    assert close(g["B"][1][:3], [min(p[i] for p in P) for i in range(3)])
        # what a meshlet shape is refused for, with its code
        ml = dict(origin=(0.0, 0.0, 0.0), step=0.25, levels=[[m1]])
        for label, mutate, code in (("two buffers", dict(buffers=2), 5), ("no levels", dict(lods=0), 5), ("an index past the vertices", dict(levels=[[dict(m1, tris=[(0, 1, 3)])]]), 5),
                                    ("a buffer smaller than its header", dict(size=0x10), 6), ("a buffer larger than the file", dict(size=1 << 24), 6)):
            got = dump(build(bones, [vb], [dict(vb=0, flags=0x12, meshes=[], meshlet=dict(ml, **mutate))]))[(0, 0)]
            assert not got["ok"] and got["reason"] == code and got["why"], (label, got)
        got = dump(build(bones, [bad], [shape]))[(0, 0)]
        assert got["reason"] == 4 and "0x1234" in got["why"]
        got = dump(build(bones, [vb], [dict(vb=0, meshes=[dict(prim=3, ifmt=1, idx=[0, 1, 6])])]))[(0, 0)]
        assert got["reason"] == 6
        got = dump(build(bones, [vb], [dict(vb=0, flags=0x12, meshes=[])]))[(0, 0)]   # (a meshlet shape whose record is an empty one)
        assert not got["ok"] and got["reason"] in (5, 6), got
        # every cut and every damaged word of a file with every kind of shape in it
        everything = build(bones, [vb, vb_of(0x1505, POINTS), vb_of(0x0E02, SNORM_POINTS)],
                           [dict(vb=0, bone=1, meshes=[dict(prim=3, ifmt=1, idx=TRIS), dict(prim=3, ifmt=0, idx=TRIS[:6])], box=box),
                            dict(vb=1, infl=1, meshes=[dict(prim=3, ifmt=2, idx=TRIS, first=0)]),
                            dict(vb=2, infl=3, meshes=[dict(prim=3, ifmt=1, idx=TRIS)]),
                            dict(vb=0, flags=0x12, meshes=[]),
                            dict(vb=0, flags=0x12, infl=0, meshes=[], meshlet=dict(origin=(-1.0, 2.0, 0.5), step=0.5, flags=0x400, levels=[[m0, m1], [m2]]), box=((0, 0, 0), (1, 1, 1)))])
        path = base / "all.bin"
        path.write_bytes(everything)
        text = run("cuts", path)
        loaded, refused = (int(x) for x in text.split("cuts ")[1].split(": ")[1].replace(" loaded, ", " ").replace(" refused", "").split("\n")[0].split())
        assert loaded > 0 and refused > 0.5 * (loaded + refused), text
        text2 = run("words", path)
        l2, r2 = (int(x) for x in text2.split("files: ")[1].replace(" loaded, ", " ").replace(" refused", "").split("\n")[0].split())
        assert l2 > 0 and r2 > 0, text2
        # the helpers on meshes made by hand, and the cache
        run("math")
        run("names")
        run("classes")
        run("cache")
        print("ok: %d meshes loaded and %d refused over every cut, %d and %d over the damaged words%s" % (loaded, refused, l2, r2, "" if sanitized else " (no sanitizer on this compiler)"))


if __name__ == "__main__":
    main()
