/* (longshot) The geometry of one shape of a model file for the map editor: host/oot_model_mesh.h. The layout, and which of it was read
   on the game's own files, is in docs/map-data.md ("The model's vertex and index data"). Written from that description. Every read goes
   through the checks below: an offset, a count or a size that does not fit the file stops the load with the reason. */
#include "oot_model_mesh.h"
#include "oot_romfs.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t ZSTD_freeDDict(struct ZSTD_DDict_s *ddict);   /* (third_party/zstd; the host links all of it, and this file needs no more) */

/* ---- the reader: the file, and the first thing that went wrong */

typedef struct {
    const uint8_t *d;
    size_t n;
    int bad;
    char *why;
    size_t cap;
    int reason;           /* MODEL_MESH_* of the first failure */
} Rd;

static void failc(Rd *r, int reason, const char *fmt, ...) {
    if (r->bad) return;
    r->bad = 1;
    r->reason = reason;
    if (!r->why || !r->cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->why, r->cap, fmt, ap);
    va_end(ap);
}

#define fail(r, ...) failc((r), MODEL_MESH_DAMAGED, __VA_ARGS__)

static int chk(Rd *r, uint64_t off, uint64_t len) {
    if (r->bad) return 0;
    if (off <= r->n && len <= r->n - off) return 1;
    fail(r, "a read of %llu bytes at 0x%llx is past the end of the file (%zu bytes)", (unsigned long long)len, (unsigned long long)off, r->n);
    return 0;
}

static uint8_t g8(Rd *r, uint64_t off) { return chk(r, off, 1) ? r->d[off] : 0; }
static uint16_t g16(Rd *r, uint64_t off) { return chk(r, off, 2) ? (uint16_t)(r->d[off] | r->d[off + 1] << 8) : 0; }
static uint32_t g32(Rd *r, uint64_t off) {
    if (!chk(r, off, 4)) return 0;
    const uint8_t *p = r->d + off;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t g64(Rd *r, uint64_t off) { return (uint64_t)g32(r, off) | (uint64_t)g32(r, off + 4) << 32; }

/* the offset stored at off: 0 (none), or somewhere inside the file */
static uint64_t gptr(Rd *r, uint64_t off) {
    const uint64_t v = g64(r, off);
    if (!r->bad && v >= r->n) fail(r, "the offset 0x%llx at 0x%llx is past the end of the file (%zu bytes)", (unsigned long long)v, (unsigned long long)off, r->n);
    return r->bad ? 0 : v;
}

/* ---- position formats: the file's code is channels << 8 | type (type 1 unsigned normalised, 2 signed normalised, 5 float) */

typedef struct {
    uint32_t code;
    unsigned width;
    const char *name;
} PosFormat;

static const PosFormat FORMATS[] = {
    {0x1805, 12, "float32 x3"},     {0x1905, 16, "float32 x4"},  {0x1505, 8, "float16 x4"},
    {0x1501, 8, "unorm16 x4"},      {0x1502, 8, "snorm16 x4"},   {0x0B01, 4, "unorm8 x4"},
    {0x0B02, 4, "snorm8 x4"},       {0x0E01, 4, "unorm10 x3"},   {0x0E02, 4, "snorm10 x3"},
};

static const PosFormat *find_format(uint32_t code) {
    for (size_t i = 0; i < sizeof FORMATS / sizeof *FORMATS; i++)
        if (FORMATS[i].code == code) return &FORMATS[i];
    return NULL;
}

const char *model_mesh_reason_text(int reason) {
    switch (reason) {
    case MODEL_MESH_OK: return "";
    case MODEL_MESH_NO_FILE: return "the model file is not there or is not a model";
    case MODEL_MESH_NO_SHAPE: return "the model has no such shape";
    case MODEL_MESH_NO_GEOMETRY: return "the shape has no geometry";
    case MODEL_MESH_FORMAT: return "the shape's vertex or index format is not one that is read";
    case MODEL_MESH_MESHLET: return "meshlets: not decoded";
    case MODEL_MESH_DAMAGED: return "the file's geometry is damaged or does not fit its size";
    case MODEL_MESH_SMOOTH_REST: return "smooth-skinned: only the rest pose is known";
    default: return "";
    }
}

const char *model_mesh_format_name(uint32_t format) {
    if (format == MODEL_MESH_FORMAT_MESHLET) return "meshlet (21-bit steps)";
    const PosFormat *f = find_format(format);
    return f ? f->name : "";
}

static float half_to_float(uint16_t h) {
    const int sign = h >> 15, e = h >> 10 & 31, m = h & 1023;
    float v;
    if (e == 0) v = ldexpf((float)m, -24);
    else if (e == 31) v = m ? NAN : INFINITY;
    else v = ldexpf((float)(m + 1024), e - 25);
    return sign ? -v : v;
}

static float f32_at(const uint8_t *p) {
    const uint32_t u = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* normalised values: unsigned over the maximum; signed over the maximum and no lower than -1 */
static float snorm(int v, int max) {
    const float f = (float)v / (float)max;
    return f < -1.0f ? -1.0f : f;
}

/* one vertex's position (three values) from the bytes at p, of a format find_format knows */
static void decode_position(uint32_t code, const uint8_t *p, float out[3]) {
    switch (code) {
    case 0x1805: case 0x1905:
        for (int k = 0; k < 3; k++) out[k] = f32_at(p + 4 * k);
        break;
    case 0x1505:
        for (int k = 0; k < 3; k++) out[k] = half_to_float((uint16_t)(p[2 * k] | p[2 * k + 1] << 8));
        break;
    case 0x1501:
        for (int k = 0; k < 3; k++) out[k] = (float)(p[2 * k] | p[2 * k + 1] << 8) / 65535.0f;
        break;
    case 0x1502:
        for (int k = 0; k < 3; k++) out[k] = snorm((int16_t)(uint16_t)(p[2 * k] | p[2 * k + 1] << 8), 32767);
        break;
    case 0x0B01:
        for (int k = 0; k < 3; k++) out[k] = (float)p[k] / 255.0f;
        break;
    case 0x0B02:
        for (int k = 0; k < 3; k++) out[k] = snorm((int8_t)p[k], 127);
        break;
    default: {   /* 0x0E01, 0x0E02: three 10-bit fields in a 32-bit word, the first in the low bits */
        const uint32_t w = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        for (int k = 0; k < 3; k++) {
            const int v = (int)(w >> (10 * k) & 1023);
            out[k] = code == 0x0E01 ? (float)v / 1023.0f : snorm(v >= 512 ? v - 1024 : v, 511);
        }
    }
    }
}

/* ---- the zstd dictionary of the model files, kept between loads */

static struct ZSTD_DDict_s *zs_dd;

static struct ZSTD_DDict_s *zs_dict(void) {
    if (!zs_dd) zs_dd = romfs_dict("zs.zsdic");
    return zs_dd;
}

void model_mesh_cache_free(void) {
    if (zs_dd) ZSTD_freeDDict(zs_dd);
    zs_dd = NULL;
}

/* ---- the mesh of a shape */

/* a position beyond this (or not a number) is a damaged file: the world is a few tens of thousands of units across, and the pieces' maths keeps its cells in 64 bits */
#define MAX_COORD 1e7f

static const uint8_t NAME_P0[3] = {'_', 'p', '0'};

void model_mesh_free(ModelMesh *m) {
    if (!m) return;
    free(m->pos);
    free(m->tri);
    memset(m, 0, sizeof *m);
}

static void bounds_of(const float *pos, uint32_t n, float lo[3], float hi[3]) {
    for (int k = 0; k < 3; k++) lo[k] = hi[k] = 0;
    for (uint32_t i = 0; i < n; i++)
        for (int k = 0; k < 3; k++) {
            if (!i || pos[3 * i + k] < lo[k]) lo[k] = pos[3 * i + k];
            if (!i || pos[3 * i + k] > hi[k]) hi[k] = pos[3 * i + k];
        }
}

typedef struct {
    uint64_t pos_at, idx_at;      /* where the vertex and the index data start in the file */
    uint32_t vertex_count, stride, pos_off, index_count, first_vertex;
    const PosFormat *fmt;
    unsigned index_width;
} Src;

/* the file's tables for one shape and level of detail, every one checked */
static void read_source(Rd *r, const ModelFile *facts, const ModelShape *s, int shape, int lod, Src *o) {
    if (g32(r, 0) != 0x53455246u) fail(r, "not a model container (no FRES magic)");   /* "FRES" */
    const uint64_t info = gptr(r, 0xB0), fm = gptr(r, 0x28);
    if (r->bad) return;
    if (!info || !fm) {
        fail(r, "the container has no buffer info or no model");
        return;
    }
    const uint64_t gpu = g64(r, info + 8), vbs = gptr(r, fm + 0x20), shapes = gptr(r, fm + 0x28);
    const int nvb = g16(r, fm + 0x68), nshape = g16(r, fm + 0x6A);
    if (r->bad) return;
    if (gpu > r->n) {
        fail(r, "the GPU data starts at 0x%llx, past the end of the file (%zu bytes)", (unsigned long long)gpu, r->n);
        return;
    }
    if (nshape != model_shape_count(facts)) {
        fail(r, "the model facts are of another file (%d shapes there, %d here)", model_shape_count(facts), nshape);
        return;
    }
    const uint64_t sh = shapes + 0x60 * (uint64_t)shape;
    const int vb = g16(r, sh + 0x56), lods = g8(r, sh + 0x5B);
    const uint64_t meshes = gptr(r, sh + 0x18);
    if (r->bad) return;
    if (lods != s->lod_count || !meshes || vb >= nvb) {
        fail(r, "the shape's levels or vertex buffer do not agree with its facts");
        return;
    }
    /* the level's mesh (0x38 bytes): the index data's offset at +0x20, the primitive type at +0x24, the index format at +0x28, the count at +0x2C, the first vertex at +0x30 */
    const uint64_t mo = meshes + 0x38 * (uint64_t)lod;
    const uint32_t prim = g32(r, mo + 0x24), ifmt = g32(r, mo + 0x28);
    o->index_count = g32(r, mo + 0x2C);
    o->first_vertex = g32(r, mo + 0x30);
    if (r->bad) return;
    if (prim != 3) {
        failc(r, MODEL_MESH_FORMAT, "the level's primitive type is %u, not a triangle list (3)", prim);
        return;
    }
    if (ifmt > 2) {
        failc(r, MODEL_MESH_FORMAT, "the index format %u is not 8, 16 or 32 bits", ifmt);
        return;
    }
    o->index_width = 1u << ifmt;
    if (o->index_count % 3) {
        fail(r, "the level has %u indices, not a whole number of triangles", o->index_count);
        return;
    }
    o->idx_at = gpu + g32(r, mo + 0x20);
    if (!chk(r, o->idx_at, (uint64_t)o->index_count * o->index_width)) return;
    /* the vertex buffer (0x58 bytes): attributes at +0x08 (0x10 bytes each: name, format at +0x08, offset at +0x0C, buffer at +0x0E), buffer sizes at
       +0x30 and strides at +0x38 (0x10 bytes each, the value first), data offset at +0x48, attribute count at +0x4C, buffer count at +0x4D, vertices at +0x50 */
    const uint64_t v = vbs + 0x58 * (uint64_t)vb;
    if (g32(r, v) != 0x58545646u) fail(r, "the vertex buffer has no FVTX magic (a meshlet shape's has none)");   /* "FVTX" */
    const uint64_t attrs = gptr(r, v + 8), sizes = gptr(r, v + 0x30), strides = gptr(r, v + 0x38);
    const int na = g8(r, v + 0x4C), nb = g8(r, v + 0x4D);
    o->vertex_count = g32(r, v + 0x50);
    const uint32_t data = g32(r, v + 0x48);
    if (r->bad) return;
    if (!attrs || !sizes || !strides || nb < 1) {
        fail(r, "the vertex buffer has no attributes, sizes or strides");
        return;
    }
    uint32_t code = 0;
    int found = 0, ids = 0;
    for (int k = 0; k < na && !found && !r->bad; k++) {
        const uint64_t a = attrs + 16 * (uint64_t)k, name = g64(r, a);
        if (r->bad) break;
        if (name >= r->n) {   /* (an id into the shared string table: not a name this can compare) */
            ids += name != 0;
            continue;
        }
        if (name && g16(r, name) == 3 && chk(r, name + 2, 3) && !memcmp(r->d + name + 2, NAME_P0, 3)) {
            found = 1;
            code = g32(r, a + 8);
            o->pos_off = g16(r, a + 0xC);
            if (g16(r, a + 0xE) != 0 && !r->bad) failc(r, MODEL_MESH_FORMAT, "the position attribute is in the vertex buffer's buffer %u, not the first", g16(r, a + 0xE));
        }
    }
    if (r->bad) return;
    if (!found) {
        failc(r, MODEL_MESH_FORMAT, "the vertex buffer has no _p0 attribute (%d attribute names are ids)", ids);
        return;
    }
    o->fmt = find_format(code);
    if (!o->fmt) {
        failc(r, MODEL_MESH_FORMAT, "the position format 0x%x is not one this reads", code);
        return;
    }
    o->stride = g32(r, strides);
    const uint32_t size = g32(r, sizes);
    if (r->bad) return;
    if ((uint64_t)o->pos_off + o->fmt->width > o->stride || (uint64_t)o->vertex_count * o->stride > size) {
        fail(r, "the position (%u + %u bytes) or the %u vertices do not fit the stride %u and the buffer's %u bytes", o->pos_off, o->fmt->width, o->vertex_count, o->stride, size);
        return;
    }
    o->pos_at = gpu + data;
    chk(r, o->pos_at, (uint64_t)o->vertex_count * o->stride);
}

static uint32_t index_at(const Src *o, const uint8_t *d, uint32_t i) {
    const uint8_t *p = d + o->idx_at + (uint64_t)i * o->index_width;
    return o->index_width == 1 ? p[0] : o->index_width == 2 ? (uint32_t)(p[0] | p[1] << 8) : (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* the mesh's last steps, whatever its source: the bounds as stored, the pose, the bounds in the model's space (takes pos and tri; frees them on failure) */
static int finish_mesh(Rd *r, const ModelFile *facts, const ModelShape *s, float *pos, uint32_t *tri, uint32_t used, uint32_t tris, int lod, int lod_count, uint32_t format, ModelMesh *mesh) {
    mesh->pos = pos, mesh->tri = tri, mesh->vertex_count = used, mesh->tri_count = tris;
    mesh->lod = lod, mesh->lod_count = lod_count, mesh->format = format;
    bounds_of(pos, used, mesh->local_min, mesh->local_max);
    if (s->influences == 0) {   /* the bone's rest pose: its world matrix, 3x4 row by row */
        const ModelBone *b = model_bone(facts, s->bone);
        mesh->pose = MODEL_MESH_BONE;
        for (uint32_t i = 0; b && i < used; i++) {
            const float x = pos[3 * i], y = pos[3 * i + 1], z = pos[3 * i + 2];
            for (int k = 0; k < 3; k++) pos[3 * i + k] = b->world[4 * k] * x + b->world[4 * k + 1] * y + b->world[4 * k + 2] * z + b->world[4 * k + 3];
        }
        for (uint32_t i = 0; i < 3 * used; i++)
            if (!(fabsf(pos[i]) <= 1e9f)) {
                fail(r, "the bone's pose puts a vertex beyond 1e9 units");
                break;
            }
    } else {
        mesh->pose = s->influences == 1 ? MODEL_MESH_RIGID : MODEL_MESH_SMOOTH;
        mesh->reason = s->influences == 1 ? MODEL_MESH_OK : MODEL_MESH_SMOOTH_REST;
    }
    if (r->bad) {
        free(tri);
        free(pos);
        memset(mesh, 0, sizeof *mesh);
        return 0;
    }
    bounds_of(pos, used, mesh->bmin, mesh->bmax);
    mesh->bytes = (uint64_t)used * 3 * sizeof *pos + (uint64_t)tris * 3 * sizeof *tri + sizeof *mesh;
    return 1;
}

/* ---- meshlet shapes: clusters of up to 64 vertices and 124 triangles, the vertices as bit-packed offsets from a base, in one buffer for the shape */

/* n bits (at most 32) from bit position pos of buf, least significant bit first; the caller has checked that they lie inside */
static uint32_t bit_field(const uint8_t *buf, uint64_t pos, int n) {
    if (n <= 0) return 0;
    const uint8_t *p = buf + (pos >> 3);
    const int sh = (int)(pos & 7);
    uint64_t v = 0;
    for (int k = 0; k < 5 && k * 8 < sh + n; k++) v |= (uint64_t)p[k] << (8 * k);
    return (uint32_t)((v >> sh) & (n == 32 ? 0xFFFFFFFFull : (1ull << n) - 1));
}

static uint32_t u32_at(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* the meshlet shape's own record gives where its buffer is; the buffer's header the bounds, the step and where each level of detail's meshlets end;
   the meshlets (a fixed size each, from the buffer's flags) the counts, the bit widths and where their bits are. All checked against the file */
static int read_meshlets(Rd *r, const ModelFile *facts, const ModelShape *s, int shape, int lod, float **out_pos, uint32_t **out_tri, uint32_t *out_nv, uint32_t *out_nt, int *lods) {
    if (g32(r, 0) != 0x53455246u) fail(r, "not a model container (no FRES magic)");
    const uint64_t info = gptr(r, 0xB0), fm = gptr(r, 0x28);
    if (r->bad) return 0;
    if (!info || !fm) {
        fail(r, "the container has no buffer info or no model");
        return 0;
    }
    const uint64_t gpu = g64(r, info + 8), shapes = gptr(r, fm + 0x28);
    const int nshape = g16(r, fm + 0x6A);
    if (r->bad) return 0;
    if (nshape != model_shape_count(facts) || gpu > r->n) {
        fail(r, "the model facts are of another file, or the GPU data starts past the end of the file");
        return 0;
    }
    const uint64_t rec = gptr(r, shapes + 0x60 * (uint64_t)shape + 0x18);
    if (r->bad) return 0;
    const uint64_t binfo = gptr(r, rec + 0x10), boffs = gptr(r, rec + 0x18);
    const int nbuf = g8(r, rec + 0x44);
    *lods = g8(r, rec + 0x45);
    if (r->bad) return 0;
    if (!binfo || !boffs || nbuf != 1 || *lods < 1 || *lods > 16) {
        failc(r, MODEL_MESH_MESHLET, "the meshlet record has %d buffers and %d levels of detail: only one buffer and 1 to 16 levels are decoded", nbuf, *lods);
        return 0;
    }
    const uint32_t size = g32(r, binfo);
    const uint64_t at = gpu + g64(r, boffs);
    if (r->bad || size < 0x54 || !chk(r, at, size)) {
        if (!r->bad) fail(r, "the meshlet buffer is %u bytes: less than its header", size);
        return 0;
    }
    const uint8_t *buf = r->d + at;
    float mn[3], step = f32_at(buf + 12);
    for (int k = 0; k < 3; k++) mn[k] = f32_at(buf + 4 * k);
    const uint32_t flags = u32_at(buf + 0x10);
    if (!(fabsf(mn[0]) <= MAX_COORD && fabsf(mn[1]) <= MAX_COORD && fabsf(mn[2]) <= MAX_COORD && step > 0 && step < 1)) {
        fail(r, "the meshlet buffer's origin or step is not a sane number");
        return 0;
    }
    uint32_t total[16];
    for (int k = 0; k < 16; k++) total[k] = u32_at(buf + 0x14 + 4 * k);
    for (int k = 1; k < 16; k++)
        if (total[k] < total[k - 1]) {
            fail(r, "the meshlet counts of the levels of detail do not grow");
            return 0;
        }
    if (lod >= *lods) lod = *lods - 1;
    /* the meshlet record's size: 40 bytes, and 8 for each texture coordinate set beyond the first (flags 0x2000, 0x10000) and each colour set (0x400, 0x800) */
    const uint32_t sets = 1u + ((flags & 0x2000) != 0) + ((flags & 0x10000) != 0), colours = ((flags & 0x400) != 0) + ((flags & 0x800) != 0);
    const uint32_t stride = 40 + 8 * (sets - 1) + 8 * colours;
    const uint32_t first = lod ? total[lod - 1] : 0, last = total[lod];
    if (0x54 + (uint64_t)stride * total[15] > size) {
        fail(r, "the %u meshlets of %u bytes do not fit the buffer's %u bytes", total[15], stride, size);
        return 0;
    }
    /* pass 1: the totals, with every meshlet's bits checked inside the buffer */
    uint64_t nv = 0, nt = 0;
    for (uint32_t k = first; k < last; k++) {
        const uint8_t *m = buf + 0x54 + (uint64_t)stride * k;
        const uint32_t w4 = u32_at(m + 16), w5 = u32_at(m + 20), w6 = u32_at(m + 24);
        const uint32_t cnt_t = w4 >> 16 & 255, cnt_v = w4 >> 24, bpv = w6 & 511, wx = w6 >> 16 & 31, wy = w6 >> 21 & 31, wz = w6 >> 26 & 31;
        const uint64_t data = (uint64_t)0x54 + (w5 >> 4);
        uint32_t ib = 1;
        while (((uint64_t)1 << ib) < cnt_v) ib++;
        const uint64_t end_bits = data * 8 + (uint64_t)cnt_v * bpv + (uint64_t)cnt_t * 3 * ib;
        if (!cnt_v || !cnt_t || wx + wy + wz > bpv || (end_bits + 7) / 8 > size) {
            failc(r, MODEL_MESH_MESHLET, "the meshlet %u has %u vertices and %u triangles of %u bits that do not fit the buffer: not decoded", k, cnt_v, cnt_t, bpv);
            return 0;
        }
        nv += cnt_v, nt += cnt_t;
    }
    if (nv > 0x7FFFFFFF || nt > 0x7FFFFFFF) {
        fail(r, "the meshlets hold too many vertices");
        return 0;
    }
    float *pos = malloc(((size_t)nv + 1) * 3 * sizeof *pos);
    uint32_t *tri = malloc(((size_t)nt + 1) * 3 * sizeof *tri);
    if (!pos || !tri) {
        free(pos);
        free(tri);
        fail(r, "out of memory");
        return 0;
    }
    uint32_t v0 = 0, t0 = 0;
    for (uint32_t k = first; k < last && !r->bad; k++) {
        const uint8_t *m = buf + 0x54 + (uint64_t)stride * k;
        const uint64_t lo = (uint64_t)u32_at(m) | (uint64_t)u32_at(m + 4) << 32;
        const uint32_t base[3] = {(uint32_t)(lo & 0x1FFFFF), (uint32_t)(lo >> 21 & 0x1FFFFF), (uint32_t)(lo >> 42 & 0x1FFFFF)};
        const uint32_t w4 = u32_at(m + 16), w5 = u32_at(m + 20), w6 = u32_at(m + 24);
        const uint32_t cnt_t = w4 >> 16 & 255, cnt_v = w4 >> 24, bpv = w6 & 511, wd[3] = {w6 >> 16 & 31, w6 >> 21 & 31, w6 >> 26 & 31};
        const uint64_t data = ((uint64_t)0x54 + (w5 >> 4)) * 8;
        for (uint32_t v = 0; v < cnt_v; v++) {
            uint64_t p = data + (uint64_t)v * bpv;
            for (int a = 0; a < 3; a++) {
                const uint32_t off = bit_field(buf, p, (int)wd[a]);
                p += wd[a];
                pos[3 * (size_t)(v0 + v) + a] = mn[a] + (float)((uint64_t)base[a] + off) * step;
            }
        }
        uint32_t ib = 1;
        while (((uint64_t)1 << ib) < cnt_v) ib++;
        const uint64_t ip = data + (uint64_t)cnt_v * bpv;
        for (uint32_t t = 0; t < cnt_t; t++)
            for (int c = 0; c < 3; c++) {
                const uint32_t idx = bit_field(buf, ip + ((uint64_t)t * 3 + (uint64_t)c) * ib, (int)ib);
                if (idx >= cnt_v) {
                    failc(r, MODEL_MESH_MESHLET, "the meshlet %u has a triangle index %u past its %u vertices: not decoded", k, idx, cnt_v);
                    break;
                }
                tri[3 * (size_t)(t0 + t) + c] = v0 + idx;
            }
        v0 += cnt_v, t0 += cnt_t;
    }
    for (uint32_t i = 0; i < 3 * v0 && !r->bad; i++)
        if (!(fabsf(pos[i]) <= MAX_COORD)) fail(r, "a meshlet vertex has a position that is not a finite number within %.0e", (double)MAX_COORD);
    if (r->bad) {
        free(pos);
        free(tri);
        return 0;
    }
    *out_pos = pos, *out_tri = tri, *out_nv = v0, *out_nt = t0;
    (void)s;
    return 1;
}

int model_mesh_from_bytes(const uint8_t *d, size_t n, const ModelFile *facts, int shape_index, int lod, ModelMesh *mesh, char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    if (!mesh) return 0;
    memset(mesh, 0, sizeof *mesh);
    Rd r = {d, n, 0, why, cap, MODEL_MESH_OK};
    const ModelShape *s = model_shape(facts, shape_index);
    if (!d) failc(&r, MODEL_MESH_NO_FILE, "no file");
    else if (!s) failc(&r, MODEL_MESH_NO_SHAPE, "the model has no shape %d", shape_index);
    else if (!(s->flags & MODEL_SHAPE_MESHLETS) && s->lod_count < 1) failc(&r, MODEL_MESH_NO_GEOMETRY, "the shape %s has no levels of detail", s->name);
    if (r.bad) return mesh->reason = r.reason, 0;
    if (lod < 0) lod = 0;
    if (s->flags & MODEL_SHAPE_MESHLETS) {
        float *pos = NULL;
        uint32_t *tri = NULL, nv = 0, nt = 0;
        int lods = 0;
        if (!read_meshlets(&r, facts, s, shape_index, lod, &pos, &tri, &nv, &nt, &lods)) return mesh->reason = r.reason, 0;
        if (lod >= lods) lod = lods - 1;
        if (!finish_mesh(&r, facts, s, pos, tri, nv, nt, lod, lods, 0, mesh)) return mesh->reason = r.reason, 0;
        mesh->format = MODEL_MESH_FORMAT_MESHLET;
        return 1;
    }
    if (lod >= s->lod_count) lod = s->lod_count - 1;
    Src o;
    memset(&o, 0, sizeof o);
    read_source(&r, facts, s, shape_index, lod, &o);
    if (r.bad) return mesh->reason = r.reason, 0;
    /* the vertices the triangles use, in the order of their first use */
    uint32_t *map = malloc(((size_t)o.vertex_count + 1) * sizeof *map), *order = malloc(((size_t)o.index_count + 1) * sizeof *order);
    uint32_t *tri = malloc(((size_t)o.index_count + 1) * sizeof *tri);
    float *pos = NULL;
    uint32_t used = 0;
    if (!map || !order || !tri) fail(&r, "out of memory");
    else memset(map, 0xFF, ((size_t)o.vertex_count + 1) * sizeof *map);
    for (uint32_t i = 0; i < o.index_count && !r.bad; i++) {
        const uint64_t v = (uint64_t)index_at(&o, d, i) + o.first_vertex;
        if (v >= o.vertex_count) {
            fail(&r, "the index %llu is past the %u vertices", (unsigned long long)v, o.vertex_count);
            break;
        }
        if (map[v] == 0xFFFFFFFFu) map[v] = used, order[used++] = (uint32_t)v;
        tri[i] = map[v];
    }
    if (!r.bad) {
        pos = malloc(((size_t)used + 1) * 3 * sizeof *pos);
        if (!pos) fail(&r, "out of memory");
    }
    for (uint32_t i = 0; i < used && !r.bad; i++) {
        decode_position(o.fmt->code, d + o.pos_at + (uint64_t)order[i] * o.stride + o.pos_off, pos + 3 * (size_t)i);
        for (int k = 0; k < 3; k++)
            if (!(fabsf(pos[3 * (size_t)i + k]) <= MAX_COORD)) fail(&r, "the vertex %u has a position that is not a finite number within %.0e", order[i], (double)MAX_COORD);
    }
    free(map);
    free(order);
    if (r.bad) {
        free(tri);
        free(pos);
        return mesh->reason = r.reason, 0;
    }
    if (!finish_mesh(&r, facts, s, pos, tri, used, o.index_count / 3, lod, s->lod_count, o.fmt->code, mesh)) return mesh->reason = r.reason, 0;
    return 1;
}

static int plain_name(const char *s) {
    const size_t len = s ? strlen(s) : 0;
    if (!len || len > 120) return 0;
    for (; *s; s++)
        if ((unsigned char)*s < 32 || *s == '/' || *s == '\\' || *s == ':') return 0;
    return 1;
}

/* Model/<project>.<model>.bfres.zs decoded, and its facts read from the same bytes */
static int open_source(const char *project, const char *model, uint8_t **d, size_t *n, ModelFile **facts, char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    *d = NULL, *facts = NULL, *n = 0;
    if (!plain_name(project) || !plain_name(model)) {
        if (why && cap) snprintf(why, cap, "the model's project or name is empty or not a file name");
        return 0;
    }
    char rel[320];
    snprintf(rel, sizeof rel, "Model/%s.%s.bfres.zs", project, model);
    size_t fn = 0;
    uint8_t *file = romfs_read(rel, &fn);
    if (!file) {
        if (why && cap) snprintf(why, cap, "%s is not there", rel);
        return 0;
    }
    struct ZSTD_DDict_s *dd = zs_dict();
    *d = dd ? romfs_unzstd(file, fn, dd, n) : NULL;
    free(file);
    if (!*d) {
        if (why && cap) snprintf(why, cap, "%s is not a zstd frame of the model files' dictionary", rel);
        return 0;
    }
    *facts = model_load_bytes(*d, *n, why, cap);
    if (!*facts) {
        free(*d);
        *d = NULL;
        return 0;
    }
    return 1;
}

int model_mesh_load(const char *project, const char *model, int shape_index, int lod, ModelMesh *mesh, char *why, size_t cap) {
    if (mesh) memset(mesh, 0, sizeof *mesh);
    uint8_t *d;
    size_t n;
    ModelFile *facts;
    if (!open_source(project, model, &d, &n, &facts, why, cap)) return mesh ? (mesh->reason = MODEL_MESH_NO_FILE, 0) : 0;
    const int ok = model_mesh_from_bytes(d, n, facts, shape_index, lod, mesh, why, cap);
    model_free(facts);
    free(d);
    return ok;
}

/* ---- decimation */

uint32_t model_mesh_decimate(const ModelMesh *mesh, uint32_t max_tris, uint32_t *out) {
    if (!mesh || !out || !max_tris) return 0;
    const uint32_t k = (uint32_t)(((uint64_t)mesh->tri_count + max_tris - 1) / max_tris);
    uint32_t w = 0;
    for (uint32_t t = 0; t < mesh->tri_count && w < max_tris; t += k ? k : 1, w++) memcpy(out + 3 * (size_t)w, mesh->tri + 3 * (size_t)t, 3 * sizeof *out);
    return w;
}

/* ---- connected pieces */

static uint32_t uf_find(uint32_t *up, uint32_t v) {
    while (up[v] != v) up[v] = up[up[v]], v = up[v];
    return v;
}

static void uf_join(uint32_t *up, uint32_t a, uint32_t b) {
    a = uf_find(up, a), b = uf_find(up, b);
    if (a != b) up[a > b ? a : b] = a < b ? a : b;   /* (the lower number is the root: the same whatever the order of the joins) */
}

typedef struct {
    int64_t x, y, z;
} Cell;

static uint32_t cell_hash(Cell c, uint32_t mask) {
    uint64_t h = (uint64_t)c.x * 0x9E3779B97F4A7C15ull ^ (uint64_t)c.y * 0xC2B2AE3D27D4EB4Full ^ (uint64_t)c.z * 0x165667B19E3779F9ull;
    h ^= h >> 29;
    return (uint32_t)h & mask;
}

static Cell cell_of(const float *p) {
    Cell c = {(int64_t)floor((double)p[0] / MODEL_PIECE_WELD), (int64_t)floor((double)p[1] / MODEL_PIECE_WELD), (int64_t)floor((double)p[2] / MODEL_PIECE_WELD)};
    return c;
}

/* joins the vertices whose positions are within the weld of each other, along every axis: cells of the weld's size, a vertex looks in its own and the 26 around it */
static int weld_vertices(const ModelMesh *m, uint32_t *up) {
    uint32_t size = 16;
    while (size < 2 * m->vertex_count) size <<= 1;
    int32_t *head = malloc((size_t)size * sizeof *head), *next = malloc(((size_t)m->vertex_count + 1) * sizeof *next);
    if (!head || !next) {
        free(head);
        free(next);
        return 0;
    }
    memset(head, 0xFF, (size_t)size * sizeof *head);
    for (uint32_t i = 0; i < m->vertex_count; i++) {
        const float *p = m->pos + 3 * (size_t)i;
        const Cell c = cell_of(p);
        for (int dx = -1; dx <= 1; dx++)
            for (int dy = -1; dy <= 1; dy++)
                for (int dz = -1; dz <= 1; dz++) {
                    const Cell q = {c.x + dx, c.y + dy, c.z + dz};
                    for (int32_t j = head[cell_hash(q, size - 1)]; j >= 0; j = next[j]) {
                        const float *o = m->pos + 3 * (size_t)j;
                        if (fabsf(o[0] - p[0]) <= MODEL_PIECE_WELD && fabsf(o[1] - p[1]) <= MODEL_PIECE_WELD && fabsf(o[2] - p[2]) <= MODEL_PIECE_WELD) uf_join(up, i, (uint32_t)j);
                    }
                }
        const uint32_t h = cell_hash(c, size - 1);
        next[i] = head[h], head[h] = (int32_t)i;
    }
    free(head);
    free(next);
    return 1;
}

typedef struct {
    uint32_t id, count, first_tri;
    double area, centre[3], weighted[3], mean[3], normal[3];
    float bmin[3], bmax[3];
    int32_t mm[3];
} Acc;

static int acc_cmp(const void *pa, const void *pb) {
    const Acc *a = pa, *b = pb;
    for (int k = 0; k < 3; k++)
        if (a->mm[k] != b->mm[k]) return a->mm[k] < b->mm[k] ? -1 : 1;
    if (a->count != b->count) return a->count < b->count ? -1 : 1;
    if (a->area != b->area) return a->area < b->area ? -1 : 1;
    return a->first_tri < b->first_tri ? -1 : a->first_tri > b->first_tri;
}

static int32_t to_mm(double v) {
    const double m = floor(v * 1000.0 + 0.5);
    return m > 2147483000.0 ? 2147483000 : m < -2147483000.0 ? -2147483000 : (int32_t)m;
}

void model_pieces_free(ModelPieces *p) {
    if (!p) return;
    free(p->piece);
    free(p->order);
    free(p->piece_of_tri);
    memset(p, 0, sizeof *p);
}

int model_mesh_pieces(const ModelMesh *m, ModelPieces *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!m || !m->tri_count) return m != NULL;
    const size_t nv = m->vertex_count, nt = m->tri_count;
    uint32_t *up = malloc((nv + 1) * sizeof *up), *slot = malloc((nv + 1) * sizeof *slot);
    int32_t *of = malloc(nt * sizeof *of);
    Acc *acc = NULL;
    int ok = up && slot && of;
    for (size_t i = 0; ok && i < nv; i++) up[i] = (uint32_t)i;
    ok = ok && weld_vertices(m, up);
    if (ok) {   /* (the triangle's own three corners are one piece) */
        for (size_t t = 0; t < nt; t++) uf_join(up, m->tri[3 * t], m->tri[3 * t + 1]), uf_join(up, m->tri[3 * t], m->tri[3 * t + 2]);
        memset(slot, 0xFF, (nv + 1) * sizeof *slot);
        acc = calloc(nt, sizeof *acc);
        ok = acc != NULL;
    }
    uint32_t np = 0;
    for (size_t t = 0; ok && t < nt; t++) {
        const uint32_t root = uf_find(up, m->tri[3 * t]);
        if (slot[root] == 0xFFFFFFFFu) {
            slot[root] = np;
            Acc *a = &acc[np++];
            a->id = slot[root], a->first_tri = (uint32_t)t;
            for (int k = 0; k < 3; k++) a->bmin[k] = INFINITY, a->bmax[k] = -INFINITY;
        }
        Acc *a = &acc[slot[root]];
        const float *p[3] = {m->pos + 3 * (size_t)m->tri[3 * t], m->pos + 3 * (size_t)m->tri[3 * t + 1], m->pos + 3 * (size_t)m->tri[3 * t + 2]};
        double e1[3], e2[3], c[3], cen[3];
        for (int k = 0; k < 3; k++) {
            e1[k] = (double)p[1][k] - p[0][k], e2[k] = (double)p[2][k] - p[0][k];
            cen[k] = ((double)p[0][k] + p[1][k] + p[2][k]) / 3.0;
            if (p[0][k] < a->bmin[k]) a->bmin[k] = p[0][k];
            if (p[1][k] < a->bmin[k]) a->bmin[k] = p[1][k];
            if (p[2][k] < a->bmin[k]) a->bmin[k] = p[2][k];
            if (p[0][k] > a->bmax[k]) a->bmax[k] = p[0][k];
            if (p[1][k] > a->bmax[k]) a->bmax[k] = p[1][k];
            if (p[2][k] > a->bmax[k]) a->bmax[k] = p[2][k];
        }
        c[0] = e1[1] * e2[2] - e1[2] * e2[1], c[1] = e1[2] * e2[0] - e1[0] * e2[2], c[2] = e1[0] * e2[1] - e1[1] * e2[0];
        const double area = 0.5 * sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        a->count++, a->area += area;
        for (int k = 0; k < 3; k++) a->weighted[k] += area * cen[k], a->mean[k] += cen[k], a->normal[k] += 0.5 * c[k];
        of[t] = (int32_t)slot[root];
    }
    for (uint32_t i = 0; ok && i < np; i++) {
        Acc *a = &acc[i];
        for (int k = 0; k < 3; k++) a->centre[k] = a->area > 0 ? a->weighted[k] / a->area : a->mean[k] / a->count, a->mm[k] = to_mm(a->centre[k]);
    }
    if (ok) {
        qsort(acc, np, sizeof *acc, acc_cmp);
        out->piece = calloc(np, sizeof *out->piece);
        out->order = malloc(nt * sizeof *out->order);
        out->piece_of_tri = malloc(nt * sizeof *out->piece_of_tri);
        uint32_t *where = malloc(np * sizeof *where), *fill = malloc(np * sizeof *fill);
        ok = out->piece && out->order && out->piece_of_tri && where && fill;
        uint32_t at = 0;
        for (uint32_t i = 0; ok && i < np; i++) {
            ModelPiece *q = &out->piece[i];
            const Acc *a = &acc[i];
            where[a->id] = i, fill[i] = 0;
            q->first = at, q->count = a->count, q->area = (float)a->area;
            for (int k = 0; k < 3; k++) q->centre[k] = (float)a->centre[k], q->normal[k] = (float)a->normal[k], q->bmin[k] = a->bmin[k], q->bmax[k] = a->bmax[k];
            at += a->count;
        }
        for (size_t t = 0; ok && t < nt; t++) {
            const uint32_t pi = where[of[t]];
            out->piece_of_tri[t] = (int32_t)pi;
            out->order[out->piece[pi].first + fill[pi]++] = (uint32_t)t;
        }
        free(where);
        free(fill);
        out->count = (int)np, out->tri_count = (uint32_t)nt;
    }
    free(up);
    free(slot);
    free(of);
    free(acc);
    if (!ok) model_pieces_free(out);
    return ok;
}

void model_piece_unit_normal(const ModelPiece *p, float out[3]) {
    const double len = sqrt((double)p->normal[0] * p->normal[0] + (double)p->normal[1] * p->normal[1] + (double)p->normal[2] * p->normal[2]);
    for (int k = 0; k < 3; k++) out[k] = len > 1e-12 ? (float)(p->normal[k] / len) : 0.0f;
}

/* ---- names */

void model_piece_name(const ModelPieces *p, int piece, ModelPieceName *out) {
    memset(out, 0, sizeof *out);
    if (!p || piece < 0 || piece >= p->count) return;
    for (int k = 0; k < 3; k++) out->mm[k] = to_mm(p->piece[piece].centre[k]);
    out->tris = p->piece[piece].count;
}

int model_piece_name_text(const ModelPieceName *name, char *buf, size_t cap) {
    if (!buf || !cap) return 0;
    const int w = snprintf(buf, cap, "%d,%d,%d:%u", name->mm[0], name->mm[1], name->mm[2], name->tris);
    return w > 0 && (size_t)w < cap;
}

static const char *parse_int(const char *s, long long *v) {
    char *end;
    if (*s != '-' && (*s < '0' || *s > '9')) return NULL;
    const long long x = strtoll(s, &end, 10);
    if (end == s || x > 2147483647ll || x < -2147483647ll) return NULL;
    *v = x;
    return end;
}

int model_piece_name_parse(const char *text, ModelPieceName *out) {
    long long v[4];
    if (!text) return 0;
    const char *s = text;
    for (int k = 0; k < 4; k++) {
        s = parse_int(s, &v[k]);
        if (!s || (k < 2 && *s++ != ',') || (k == 2 && *s++ != ':')) return 0;
    }
    if (*s || v[3] < 0) return 0;
    for (int k = 0; k < 3; k++) out->mm[k] = (int32_t)v[k];
    out->tris = (uint32_t)v[3];
    return 1;
}

int model_piece_find(const ModelPieces *p, const ModelPieceName *name, float tolerance, int *index) {
    if (index) *index = -1;
    if (!p || !name) return MODEL_PIECE_MISSING;
    double best = 1e300;
    int at = -1;
    for (int i = 0; i < p->count; i++) {
        if (p->piece[i].count != name->tris) continue;
        ModelPieceName n;
        model_piece_name(p, i, &n);
        if (n.mm[0] == name->mm[0] && n.mm[1] == name->mm[1] && n.mm[2] == name->mm[2]) {
            if (index) *index = i;
            return MODEL_PIECE_EXACT;
        }
        double d2 = 0;
        for (int k = 0; k < 3; k++) {
            const double d = ((double)p->piece[i].centre[k] * 1000.0 - name->mm[k]) / 1000.0;
            d2 += d * d;
        }
        if (d2 < best) best = d2, at = i;
    }
    if (at < 0 || tolerance < 0 || best > (double)tolerance * tolerance) return MODEL_PIECE_MISSING;
    if (index) *index = at;
    return MODEL_PIECE_NEAR;
}

/* ---- picking */

typedef struct {
    double a[9], t[3];   /* x -> a * x + t */
} Affine;

static void affine_of(const float *xf, Affine *m) {
    static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (!xf) xf = identity;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) m->a[3 * i + j] = xf[4 * i + j];
        m->t[i] = xf[4 * i + 3];
    }
}

static void apply(const Affine *m, const double in[3], double out[3]) {
    for (int i = 0; i < 3; i++) out[i] = m->a[3 * i] * in[0] + m->a[3 * i + 1] * in[1] + m->a[3 * i + 2] * in[2] + m->t[i];
}

static int invert(const Affine *m, Affine *inv) {
    const double *a = m->a;
    const double c0 = a[4] * a[8] - a[5] * a[7], c1 = a[5] * a[6] - a[3] * a[8], c2 = a[3] * a[7] - a[4] * a[6];
    const double det = a[0] * c0 + a[1] * c1 + a[2] * c2;
    if (!(fabs(det) > 1e-18)) return 0;
    const double r = 1.0 / det;
    inv->a[0] = c0 * r, inv->a[1] = (a[2] * a[7] - a[1] * a[8]) * r, inv->a[2] = (a[1] * a[5] - a[2] * a[4]) * r;
    inv->a[3] = c1 * r, inv->a[4] = (a[0] * a[8] - a[2] * a[6]) * r, inv->a[5] = (a[2] * a[3] - a[0] * a[5]) * r;
    inv->a[6] = c2 * r, inv->a[7] = (a[1] * a[6] - a[0] * a[7]) * r, inv->a[8] = (a[0] * a[4] - a[1] * a[3]) * r;
    for (int i = 0; i < 3; i++) inv->t[i] = -(inv->a[3 * i] * m->t[0] + inv->a[3 * i + 1] * m->t[1] + inv->a[3 * i + 2] * m->t[2]);
    return 1;
}

static int piece_of(const ModelMesh *mesh, const ModelPieces *pieces, uint32_t tri) {
    return pieces && pieces->tri_count == mesh->tri_count && pieces->piece_of_tri ? pieces->piece_of_tri[tri] : -1;
}

int model_mesh_ray(const ModelMesh *mesh, const ModelPieces *pieces, const float *xf, const float origin[3], const float dir[3], ModelMeshHit *hit) {
    Affine fwd, inv;
    if (!mesh || !origin || !dir || !hit) return 0;
    affine_of(xf, &fwd);
    if (!invert(&fwd, &inv)) return 0;
    const double o_w[3] = {origin[0], origin[1], origin[2]}, d_w[3] = {dir[0], dir[1], dir[2]};
    double o[3], d[3];
    apply(&inv, o_w, o);
    for (int i = 0; i < 3; i++) d[i] = inv.a[3 * i] * d_w[0] + inv.a[3 * i + 1] * d_w[1] + inv.a[3 * i + 2] * d_w[2];   /* (a direction: no translation) */
    double best = 1e300;
    int64_t at = -1;
    for (uint32_t t = 0; t < mesh->tri_count; t++) {
        const float *p0 = mesh->pos + 3 * (size_t)mesh->tri[3 * t], *p1 = mesh->pos + 3 * (size_t)mesh->tri[3 * t + 1], *p2 = mesh->pos + 3 * (size_t)mesh->tri[3 * t + 2];
        double e1[3], e2[3], pv[3], tv[3], qv[3];
        for (int k = 0; k < 3; k++) e1[k] = (double)p1[k] - p0[k], e2[k] = (double)p2[k] - p0[k], tv[k] = o[k] - p0[k];
        pv[0] = d[1] * e2[2] - d[2] * e2[1], pv[1] = d[2] * e2[0] - d[0] * e2[2], pv[2] = d[0] * e2[1] - d[1] * e2[0];
        const double det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
        if (fabs(det) < 1e-14) continue;   /* (parallel to the triangle, or a triangle with no area) */
        const double u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) / det;
        if (u < -1e-9 || u > 1 + 1e-9) continue;
        qv[0] = tv[1] * e1[2] - tv[2] * e1[1], qv[1] = tv[2] * e1[0] - tv[0] * e1[2], qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
        const double v = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) / det;
        if (v < -1e-9 || u + v > 1 + 1e-9) continue;
        const double dist = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) / det;
        if (dist >= 0 && dist < best) best = dist, at = t;
    }
    if (at < 0) return 0;
    memset(hit, 0, sizeof *hit);
    hit->t = (float)best, hit->tri = (uint32_t)at, hit->piece = piece_of(mesh, pieces, (uint32_t)at);
    for (int k = 0; k < 3; k++) hit->point[k] = (float)(o_w[k] + best * d_w[k]);
    return 1;
}

static void dot3(const double a[3], const double b[3], double *r) { *r = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* the point of triangle (a, b, c) nearest to p */
static void closest_on_triangle(const double p[3], const double a[3], const double b[3], const double c[3], double out[3]) {
    double ab[3], ac[3], ap[3], bp[3], cp[3];
    for (int k = 0; k < 3; k++) ab[k] = b[k] - a[k], ac[k] = c[k] - a[k], ap[k] = p[k] - a[k], bp[k] = p[k] - b[k], cp[k] = p[k] - c[k];
    double d1, d2, d3, d4, d5, d6;
    dot3(ab, ap, &d1), dot3(ac, ap, &d2), dot3(ab, bp, &d3), dot3(ac, bp, &d4), dot3(ab, cp, &d5), dot3(ac, cp, &d6);
    double s, t;
    if (d1 <= 0 && d2 <= 0) s = 0, t = 0;   /* the corner a */
    else if (d3 >= 0 && d4 <= d3) s = 1, t = 0;   /* b */
    else if (d6 >= 0 && d5 <= d6) s = 0, t = 1;   /* c */
    else {
        const double vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
        if (vc <= 0 && d1 >= 0 && d3 <= 0) s = d1 / (d1 - d3), t = 0;   /* the edge ab */
        else if (vb <= 0 && d2 >= 0 && d6 <= 0) s = 0, t = d2 / (d2 - d6);   /* the edge ac */
        else if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) t = (d4 - d3) / ((d4 - d3) + (d5 - d6)), s = 1 - t;   /* the edge bc */
        else {
            const double sum = va + vb + vc, den = sum != 0 ? 1.0 / sum : 0;
            s = vb * den, t = vc * den;
        }
    }
    for (int k = 0; k < 3; k++) out[k] = a[k] + s * ab[k] + t * ac[k];
}

int model_mesh_nearest(const ModelMesh *mesh, const ModelPieces *pieces, const float *xf, const float point[3], float tolerance, ModelMeshHit *hit) {
    Affine fwd, inv;
    if (!mesh || !point || !hit || !(tolerance >= 0)) return 0;
    affine_of(xf, &fwd);
    if (!invert(&fwd, &inv)) return 0;
    const double pw[3] = {point[0], point[1], point[2]};
    double p[3];
    apply(&inv, pw, p);
    double best = (double)tolerance * tolerance, bp[3] = {0, 0, 0};
    int64_t at = -1;
    for (uint32_t t = 0; t < mesh->tri_count; t++) {
        double v[3][3], q[3], w[3];
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < 3; k++) v[c][k] = mesh->pos[3 * (size_t)mesh->tri[3 * t + c] + k];
        closest_on_triangle(p, v[0], v[1], v[2], q);
        apply(&fwd, q, w);   /* (distances count in the point's own space, whatever the placement scales) */
        const double d2 = (w[0] - pw[0]) * (w[0] - pw[0]) + (w[1] - pw[1]) * (w[1] - pw[1]) + (w[2] - pw[2]) * (w[2] - pw[2]);
        if (d2 <= best) best = d2, at = t, memcpy(bp, w, sizeof bp);
    }
    if (at < 0) return 0;
    memset(hit, 0, sizeof *hit);
    hit->t = (float)sqrt(best), hit->tri = (uint32_t)at, hit->piece = piece_of(mesh, pieces, (uint32_t)at);
    for (int k = 0; k < 3; k++) hit->point[k] = (float)bp[k];
    return 1;
}

/* ---- the cache */

typedef struct {
    ModelMeshEntry e;             /* (first: the pointer handed out is the entry's) */
    ModelPieces pieces;
    char *project, *model;
    int shape, lod;
    uint64_t stamp, bytes;
} CacheEntry;

struct ModelMeshCache {
    CacheEntry **entry;
    int count, room;
    uint64_t cap, total, clock;
    int last_reason;                 /* MODEL_MESH_* of the last get that failed (0 after one that did not) */
    char *src_project, *src_model;   /* the last model's decoded file and facts, for the next shape of it (not counted in the cap) */
    uint8_t *src_d;
    size_t src_n;
    ModelFile *src_facts;
};

static void entry_free(CacheEntry *e) {
    model_mesh_free(&e->e.mesh);
    model_pieces_free(&e->pieces);
    free(e->project);
    free(e->model);
    free(e);
}

static void source_drop(ModelMeshCache *c) {
    model_free(c->src_facts);
    free(c->src_d);
    free(c->src_project);
    free(c->src_model);
    c->src_facts = NULL, c->src_d = NULL, c->src_project = c->src_model = NULL, c->src_n = 0;
}

ModelMeshCache *model_mesh_cache_new(uint64_t cap_bytes) {
    ModelMeshCache *c = calloc(1, sizeof *c);
    if (c) c->cap = cap_bytes;
    return c;
}

void model_mesh_cache_free_all(ModelMeshCache *c) {
    if (!c) return;
    for (int i = 0; i < c->count; i++) entry_free(c->entry[i]);
    free(c->entry);
    source_drop(c);
    free(c);
}

int model_mesh_cache_reason(const ModelMeshCache *c) { return c ? c->last_reason : MODEL_MESH_OK; }
uint64_t model_mesh_cache_bytes(const ModelMeshCache *c) { return c ? c->total : 0; }
int model_mesh_cache_count(const ModelMeshCache *c) { return c ? c->count : 0; }

/* frees the least recently used until the cache is within its cap; keep is never freed */
static void evict(ModelMeshCache *c, const CacheEntry *keep) {
    while (c->total > c->cap && c->count > 1) {
        int at = -1;
        for (int i = 0; i < c->count; i++)
            if (c->entry[i] != keep && (at < 0 || c->entry[i]->stamp < c->entry[at]->stamp)) at = i;
        if (at < 0) break;
        c->total -= c->entry[at]->bytes;
        entry_free(c->entry[at]);
        c->entry[at] = c->entry[--c->count];
    }
}

static char *dup_str(const char *s) {
    const size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

const ModelMeshEntry *model_mesh_cache_get(ModelMeshCache *c, const char *project, const char *model, int shape_index, int lod, char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    if (!c || !project || !model) return NULL;
    if (lod < 0) lod = 0;
    for (int i = 0; i < c->count; i++) {
        CacheEntry *e = c->entry[i];
        if (e->shape == shape_index && e->lod == lod && !strcmp(e->project, project) && !strcmp(e->model, model)) {
            e->stamp = ++c->clock;
            c->last_reason = MODEL_MESH_OK;
            return &e->e;
        }
    }
    if (!c->src_facts || !c->src_project || strcmp(c->src_project, project) || strcmp(c->src_model, model)) {
        source_drop(c);
        if (!open_source(project, model, &c->src_d, &c->src_n, &c->src_facts, why, cap)) return c->last_reason = MODEL_MESH_NO_FILE, NULL;
        c->src_project = dup_str(project), c->src_model = dup_str(model);
    }
    CacheEntry *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    if (!model_mesh_from_bytes(c->src_d, c->src_n, c->src_facts, shape_index, lod, &e->e.mesh, why, cap)) {
        c->last_reason = e->e.mesh.reason;
        free(e);
        return NULL;
    }
    c->last_reason = MODEL_MESH_OK;
    e->project = dup_str(project), e->model = dup_str(model);
    e->shape = shape_index, e->lod = lod, e->stamp = ++c->clock, e->bytes = e->e.mesh.bytes;
    if (c->count == c->room) {
        CacheEntry **bigger = realloc(c->entry, (size_t)(c->room ? 2 * c->room : 16) * sizeof *bigger);
        if (!bigger || !e->project || !e->model) {
            entry_free(e);
            return NULL;
        }
        c->entry = bigger, c->room = c->room ? 2 * c->room : 16;
    }
    c->entry[c->count++] = e;
    c->total += e->bytes;
    evict(c, e);
    return &e->e;
}

const ModelPieces *model_mesh_cache_pieces(ModelMeshCache *c, const ModelMeshEntry *entry) {
    if (!c || !entry) return NULL;
    CacheEntry *e = NULL;
    for (int i = 0; i < c->count && !e; i++)
        if (&c->entry[i]->e == entry) e = c->entry[i];
    if (!e) return NULL;
    if (!e->e.pieces) {
        if (!model_mesh_pieces(&e->e.mesh, &e->pieces)) return NULL;
        e->e.pieces = &e->pieces;
        const uint64_t extra = (uint64_t)e->pieces.count * sizeof(ModelPiece) + (uint64_t)e->pieces.tri_count * 2 * sizeof(uint32_t);
        e->bytes += extra, c->total += extra;
        e->stamp = ++c->clock;
        evict(c, e);
    }
    return e->e.pieces;
}

/* ---- the surfaces as a tree: shape names */

int model_shape_node(const char *shape_name, const char *material_name, char *node, size_t cap) {
    const size_t n = shape_name ? strlen(shape_name) : 0, m = material_name ? strlen(material_name) : 0;
    int form = MODEL_NODE_WHOLE;
    size_t len = n;
    if (!n || (m && n == m && !memcmp(shape_name, material_name, n))) form = MODEL_NODE_NONE, len = 0;
    else if (m && n >= m + 2 && !memcmp(shape_name + n - m, material_name, m) && shape_name[n - m - 1] == '_' && shape_name[n - m - 2] == '_') form = MODEL_NODE_CLEAN, len = n - m - 2;
    if (node && cap) {
        const size_t w = len < cap - 1 ? len : cap - 1;
        if (w) memcpy(node, shape_name, w);
        node[w] = 0;
    }
    return form;
}

static const char *const DEFAULT_WORDS[] = {"group", "polysurface", "pcube", "pcylinder", "pplane", "psphere", "pcone", "ptorus", "ppipe", "pasted", "mesh", "modelparts",
                                            "loadgeo", "displaced", "model", "geometry", "geo", "low", "high", "lod", "merge", "splitted", "pieces", "transform",
                                            "default", "object", "shape", "node", "uv"};

static int has_text(const char *s, const char *needle) {
    const size_t k = strlen(needle);
    for (; *s; s++) {
        size_t j = 0;
        while (j < k && s[j] && (s[j] >= 'A' && s[j] <= 'Z' ? s[j] | 32 : s[j]) == needle[j]) j++;
        if (j == k) return 1;
    }
    return 0;
}

int model_node_is_generic(const char *node) {
    if (!node) return 1;
    if (has_text(node, "owl_geometry") || has_text(node, "generator") || has_text(node, "maker")) return 1;
    while (*node) {   /* the words between underscores, digits taken out: every one a default word (or nothing) */
        char w[24];
        size_t k = 0;
        int more = 0;
        for (; *node && *node != '_'; node++) {
            if (*node >= '0' && *node <= '9') continue;
            if (k < sizeof w - 1) w[k++] = (char)(*node | 32);
            else more = 1;
        }
        w[k] = 0;
        if (*node == '_') node++;
        if (!k) continue;
        int known = 0;
        for (size_t i = 0; i < sizeof DEFAULT_WORDS / sizeof *DEFAULT_WORDS && !known; i++) known = !more && !strcmp(w, DEFAULT_WORDS[i]);
        if (!known) return 0;
    }
    return 1;
}

void model_node_groups_free(ModelNodeGroups *g) {
    if (!g) return;
    for (int i = 0; i < g->count; i++) {
        free(g->group[i].node);
        free(g->group[i].shape);
    }
    free(g->group);
    memset(g, 0, sizeof *g);
}

typedef struct {
    char *node;
    int shape;
} NodeKey;

static int node_key_cmp(const void *pa, const void *pb) {
    const NodeKey *a = pa, *b = pb;
    const int c = strcmp(a->node, b->node);
    return c ? c : (a->shape > b->shape) - (a->shape < b->shape);
}

int model_node_groups(const char *const *shape_names, const char *const *material_names, int n, ModelNodeGroups *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (n <= 0 || !shape_names) return n == 0;
    NodeKey *keys = calloc((size_t)n, sizeof *keys);
    int ok = keys != NULL;
    for (int i = 0; ok && i < n; i++) {
        const char *name = shape_names[i] ? shape_names[i] : "";
        keys[i].node = malloc(strlen(name) + 1);
        keys[i].shape = i;
        ok = keys[i].node != NULL;
        if (ok) model_shape_node(name, material_names ? material_names[i] : NULL, keys[i].node, strlen(name) + 1);
    }
    if (ok) {
        qsort(keys, (size_t)n, sizeof *keys, node_key_cmp);
        out->group = calloc((size_t)n, sizeof *out->group);
        ok = out->group != NULL;
    }
    for (int i = 0; ok && i < n;) {
        int j = i;
        while (j < n && !strcmp(keys[j].node, keys[i].node)) j++;
        ModelNodeGroup *g = &out->group[out->count++];
        g->node = keys[i].node, keys[i].node = NULL;   /* (the group keeps the name) */
        g->count = j - i, g->generic = model_node_is_generic(g->node);
        g->shape = malloc((size_t)g->count * sizeof *g->shape);
        if (!g->shape) ok = 0;
        for (int k = i; ok && k < j; k++) g->shape[k - i] = keys[k].shape;
        out->meaningful += !g->generic;
        i = j;
    }
    for (int i = 0; keys && i < n; i++) free(keys[i].node);
    free(keys);
    if (!ok) model_node_groups_free(out);
    return ok;
}

int model_node_groups_of(const ModelFile *facts, ModelNodeGroups *out) {
    const int n = model_shape_count(facts);
    const char **names = calloc((size_t)n + 1, sizeof *names), **mats = calloc((size_t)n + 1, sizeof *mats);
    int ok = names && mats;
    for (int i = 0; ok && i < n; i++) {
        const ModelShape *s = model_shape(facts, i);
        const ModelMaterial *m = model_material(facts, s->material);
        names[i] = s->name, mats[i] = m ? m->name : "";
    }
    ok = ok && model_node_groups(names, mats, n, out);
    free(names);
    free(mats);
    if (!ok && out) memset(out, 0, sizeof *out);
    return ok;
}

float model_piece_placed_area(const ModelMesh *mesh, const ModelPieces *pieces, int piece, const float *xf) {
    if (!mesh || !pieces || piece < 0 || piece >= pieces->count) return 0;
    const ModelPiece *pc = &pieces->piece[piece];
    double area = 0;
    for (uint32_t i = 0; i < pc->count; i++) {
        const uint32_t t = pieces->order[pc->first + i];
        double w[3][3];
        for (int k = 0; k < 3; k++) {
            const float *p = mesh->pos + 3 * mesh->tri[3 * t + (uint32_t)k];
            for (int r = 0; r < 3; r++) w[k][r] = xf ? xf[r * 4] * p[0] + xf[r * 4 + 1] * p[1] + xf[r * 4 + 2] * p[2] + xf[r * 4 + 3] : p[r];
        }
        const double ux = w[1][0] - w[0][0], uy = w[1][1] - w[0][1], uz = w[1][2] - w[0][2], vx = w[2][0] - w[0][0], vy = w[2][1] - w[0][1], vz = w[2][2] - w[0][2];
        const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
        area += 0.5 * sqrt(cx * cx + cy * cy + cz * cz);
    }
    return (float)area;
}

void model_placed_normal(const float *xf, const float n[3], float out[3]) {
    float v[3] = {n[0], n[1], n[2]};
    if (xf) {
        const float a = xf[0], b = xf[1], c = xf[2], d = xf[4], e = xf[5], f = xf[6], g = xf[8], h = xf[9], i = xf[10];
        v[0] = (e * i - f * h) * n[0] + (f * g - d * i) * n[1] + (d * h - e * g) * n[2];
        v[1] = (c * h - b * i) * n[0] + (a * i - c * g) * n[1] + (b * g - a * h) * n[2];
        v[2] = (b * f - c * e) * n[0] + (c * d - a * f) * n[1] + (a * e - b * d) * n[2];
    }
    const float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    out[0] = l > 0 ? v[0] / l : 0, out[1] = l > 0 ? v[1] / l : 1, out[2] = l > 0 ? v[2] / l : 0;
}
