/* (longshot) The facts of a model file for the map editor: host/oot_model.h. The layout, and which of it was read on the game's
   own files, is in docs/map-data.md ("The model file"). Version 10 of the format, little-endian; one model per file. Every read
   goes through the checks below: an offset, a count or a name that does not fit the file stops the load with the reason. */
#include "oot_model.h"
#include "oot_romfs.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t ZSTD_freeDDict(struct ZSTD_DDict_s *ddict);   /* (third_party/zstd; the host links all of it, and this file needs no more) */

#define MAGIC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define POOL_CHUNK 65536
#define POOL_CAP ((size_t)256 << 20)   /* (what one model may take, whatever its file says) */

/* ---- memory kept for a model: chunks, freed together */

typedef struct Chunk {
    struct Chunk *next;
    size_t used, cap;
    uint64_t data[];   /* (8-byte aligned) */
} Chunk;

struct ModelFile {
    Chunk *pool;
    const char *name, *file_name;
    ModelShape *shapes;
    int shape_n;
    ModelMaterial *mats;
    int mat_n;
    ModelBone *bones;
    int bone_n, euler;
    uint16_t *palette;
    int palette_n, smooth_n;
    float *inverse;
    ModelBounds bounds;
};

void model_free(ModelFile *m) {
    if (!m) return;
    for (Chunk *c = m->pool, *next; c; c = next) next = c->next, free(c);
    free(m);
}

/* ---- the reader: the file, and the first thing that went wrong */

typedef struct {
    const uint8_t *d;
    size_t n;
    int ids;              /* names may be ids into Shader/ExternalBinaryString.bfres.zs (the header's flags) */
    ModelFile *m;
    size_t pool_left;     /* bytes the model may still take */
    int bad;
    char *why;
    size_t cap;
} Rd;

static void fail(Rd *r, const char *fmt, ...) {
    if (r->bad) return;
    r->bad = 1;
    if (!r->why || !r->cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->why, r->cap, fmt, ap);
    va_end(ap);
}

static void *pool_alloc(Rd *r, size_t bytes) {
    bytes = (bytes + 7) & ~(size_t)7;
    if (r->bad) return NULL;
    if (bytes > r->pool_left) {
        fail(r, "the model's tables would take more memory than its file (%zu bytes) can hold", r->n);
        return NULL;
    }
    Chunk *c = r->m->pool;
    if (!c || c->cap - c->used < bytes) {
        const size_t cap = bytes > POOL_CHUNK ? bytes : POOL_CHUNK;
        c = calloc(1, sizeof *c + cap);
        if (!c) {
            fail(r, "out of memory");
            return NULL;
        }
        c->next = r->m->pool, c->cap = cap;
        r->m->pool = c;
    }
    void *p = (char *)c->data + c->used;
    c->used += bytes;
    r->pool_left -= bytes;
    return p;
}

/* an array of count elements of size, zeroed (a count the file's size cannot hold fails first) */
static void *pool_array(Rd *r, size_t count, size_t size) {
    if (!count) return NULL;
    if (size && count > r->pool_left / size) {
        fail(r, "a table of %zu entries does not fit the memory the file's size allows", count);
        return NULL;
    }
    return pool_alloc(r, count * size);
}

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
static float gf(Rd *r, uint64_t off) {
    const uint32_t v = g32(r, off);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

/* the offset stored at off: 0 (none), or somewhere inside the file */
static uint64_t gptr(Rd *r, uint64_t off) {
    const uint64_t v = g64(r, off);
    if (!r->bad && v >= r->n) fail(r, "the offset 0x%llx at 0x%llx is past the end of the file (%zu bytes)", (unsigned long long)v, (unsigned long long)off, r->n);
    return r->bad ? 0 : v;
}

/* a structure that must start with its magic */
static uint64_t gstruct(Rd *r, uint64_t off, uint32_t magic, const char *what) {
    if (g32(r, off) != magic && !r->bad) fail(r, "%s at 0x%llx has no %c%c%c%c magic", what, (unsigned long long)off, magic & 255, magic >> 8 & 255, magic >> 16 & 255, magic >> 24);
    return off;
}

/* ---- the shared string table (Shader/ExternalBinaryString.bfres.zs): the ids that a model's names may be */

static struct {
    uint8_t *d;
    size_t n;
    uint64_t ids, dict;
    uint32_t count;
    int sorted;
    struct ZSTD_DDict_s *zs;   /* (zs.zsdic of Pack/ZsDic.pack.zs: the dictionary of the model files) */
} E;

static struct ZSTD_DDict_s *zs_dict(void) {
    if (!E.zs) E.zs = romfs_dict("zs.zsdic");
    return E.zs;
}

void model_cache_free(void) {
    free(E.d);
    if (E.zs) ZSTD_freeDDict(E.zs);
    memset(&E, 0, sizeof E);
}

static int ext_load(Rd *r) {
    if (E.d) return 1;
    size_t n = 0, size = 0;
    uint8_t *file = romfs_read("Shader/ExternalBinaryString.bfres.zs", &n);
    struct ZSTD_DDict_s *dd = file ? zs_dict() : NULL;
    uint8_t *d = dd ? romfs_unzstd(file, n, dd, &size) : NULL;
    free(file);
    if (!d) {
        fail(r, "the shared string table (Shader/ExternalBinaryString.bfres.zs) could not be read");
        return 0;
    }
    Rd e = {d, size, 0, NULL, 0, 0, NULL, 0};
    E.ids = g64(&e, 0xB8), E.dict = g64(&e, 0xC0);
    const int32_t count = (int32_t)g32(&e, E.dict + 4);
    if (!e.bad && (g32(&e, 0) != MAGIC('F', 'R', 'E', 'S') || count < 0 || !chk(&e, E.ids, 8 * (uint64_t)count) || !chk(&e, E.dict + 8, 16 * ((uint64_t)count + 1)))) e.bad = 1;
    if (e.bad) {
        free(d);
        fail(r, "the shared string table is not a model container with an id list and a dictionary");
        return 0;
    }
    E.d = d, E.n = size, E.count = (uint32_t)count, E.sorted = 1;
    for (uint32_t i = 1; i < E.count; i++)
        if (g64(&e, E.ids + 8 * (uint64_t)i) < g64(&e, E.ids + 8 * (uint64_t)(i - 1))) E.sorted = 0;
    return 1;
}

/* the string of id: where it is in the table (a length and bytes), 0 when the table has no such id */
static int ext_find(Rd *r, uint64_t id, const uint8_t **p, size_t *len) {
    if (!ext_load(r)) return 0;
    Rd e = {E.d, E.n, 0, NULL, 0, 0, NULL, 0};
    int64_t at = -1;
    if (E.sorted) {
        int64_t lo = 0, hi = (int64_t)E.count - 1;
        while (lo <= hi && at < 0) {
            const int64_t mid = (lo + hi) / 2;
            const uint64_t v = g64(&e, E.ids + 8 * (uint64_t)mid);
            if (v == id) at = mid;
            else if (v < id) lo = mid + 1;
            else hi = mid - 1;
        }
    } else {
        for (uint32_t i = 0; i < E.count && at < 0; i++)
            if (g64(&e, E.ids + 8 * (uint64_t)i) == id) at = i;
    }
    if (at < 0) {
        fail(r, "a name is the id 0x%llx, which the shared string table does not have", (unsigned long long)id);
        return 0;
    }
    const uint64_t s = g64(&e, E.dict + 8 + 16 * ((uint64_t)at + 1) + 8);
    const uint16_t l = g16(&e, s);
    if (e.bad || !chk(&e, s + 2, l)) {
        fail(r, "the shared string table's entry for id 0x%llx is cut short", (unsigned long long)id);
        return 0;
    }
    *p = E.d + s + 2, *len = l;
    return 1;
}

/* ---- names */

/* the name in the u64 field at field: nothing, an offset to a length and the bytes, or (when the file allows) an id */
static int str_view(Rd *r, uint64_t field, const uint8_t **p, size_t *len) {
    static const uint8_t none[1] = {0};
    const uint64_t v = g64(r, field);
    if (r->bad) return 0;
    *p = none, *len = 0;
    if (!v) return 1;
    if (v >= r->n) {
        if (!r->ids) {
            fail(r, "the name at 0x%llx is the id 0x%llx but the file's flags do not allow ids", (unsigned long long)field, (unsigned long long)v);
            return 0;
        }
        return ext_find(r, v, p, len);
    }
    const uint16_t l = g16(r, v);
    if (!chk(r, v + 2, l)) return 0;
    *p = r->d + v + 2, *len = l;
    return 1;
}

static const char *pool_str(Rd *r, uint64_t field) {
    const uint8_t *p;
    size_t len;
    if (!str_view(r, field, &p, &len)) return "";
    char *s = pool_alloc(r, len + 1);
    if (!s) return "";
    memcpy(s, p, len);
    s[len] = 0;
    return s;
}

static int has_word(const uint8_t *p, size_t len, const char *a, const char *b) {
    for (size_t i = 0; i < len; i++) {
        for (int k = 0; k < 2; k++) {
            const char *w = k ? b : a;
            size_t j = 0;
            while (w[j] && i + j < len && (p[i + j] | 32) == w[j]) j++;
            if (!w[j]) return 1;
        }
    }
    return 0;
}

static int emission_name(const uint8_t *p, size_t len) { return has_word(p, len, "emission", "glow"); }

int model_sampler_is_emission(const char *s) {
    if (!s) return 0;
    if (*s == '_') s++;
    if (s[0] != 'e') return 0;
    s += (s[1] == 'c' || s[1] == 'm') ? 2 : 1;
    if (*s < '0' || *s > '9') return 0;
    while (*s >= '0' && *s <= '9') s++;
    return !*s;
}

/* a dictionary: the number of names it has (0 for none) */
static int dict_count(Rd *r, uint64_t o) {
    if (!o) return 0;
    const int32_t c = (int32_t)g32(r, o + 4);
    if (r->bad) return 0;
    if (c < 0 || !chk(r, o + 8, 16 * ((uint64_t)c + 1))) {
        fail(r, "the dictionary at 0x%llx has %d entries, which its file cannot hold", (unsigned long long)o, c);
        return 0;
    }
    return c;
}

/* the field of dictionary o that holds the name of element i */
static uint64_t dict_field(uint64_t o, int i) { return o + 8 + 16 * ((uint64_t)i + 1) + 8; }

/* ---- the skeleton */

static void mul34(const float a[12], const float b[12], float out[12]) {
    float t[12];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) t[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j];
        t[i * 4 + 3] = a[i * 4] * b[3] + a[i * 4 + 1] * b[7] + a[i * 4 + 2] * b[11] + a[i * 4 + 3];
    }
    memcpy(out, t, sizeof t);
}

static void local_matrix(const ModelBone *b, int euler, float out[12]) {
    float rot[9];
    if (euler) {   /* (z * y * x) */
        const float cx = cosf(b->rotate[0]), sx = sinf(b->rotate[0]), cy = cosf(b->rotate[1]), sy = sinf(b->rotate[1]);
        const float cz = cosf(b->rotate[2]), sz = sinf(b->rotate[2]);
        const float m[9] = {cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx,
                            sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx,
                            -sy,     cy * sx,                cy * cx};
        memcpy(rot, m, sizeof m);
    } else {
        float x = b->rotate[0], y = b->rotate[1], z = b->rotate[2], w = b->rotate[3];
        const float len = sqrtf(x * x + y * y + z * z + w * w);
        if (len > 0) x /= len, y /= len, z /= len, w /= len;
        else x = y = z = 0, w = 1;
        const float m[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),
                            2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                            2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)};
        memcpy(rot, m, sizeof m);
    }
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) out[i * 4 + j] = rot[i * 3 + j] * b->scale[j];
        out[i * 4 + 3] = b->translate[i];
    }
}

/* every bone's rest pose in the model's space: the parent's times its own */
static void bone_worlds(Rd *r, ModelBone *bones, int n, int euler) {
    int *state = calloc((size_t)n * 2 + 1, sizeof *state), *stack = state + n;
    if (!state) {
        fail(r, "out of memory");
        return;
    }
    static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int i = 0; i < n && !r->bad; i++) {
        int sp = 0, j = i;
        while (j >= 0 && state[j] == 0) state[j] = 1, stack[sp++] = j, j = bones[j].parent;
        if (j >= 0 && state[j] == 1) {
            fail(r, "the bone %d is its own ancestor", j);
            break;
        }
        while (sp > 0) {
            const int k = stack[--sp];
            float local[12];
            local_matrix(&bones[k], euler, local);
            mul34(bones[k].parent >= 0 ? bones[bones[k].parent].world : identity, local, bones[k].world);
            state[k] = 2;
        }
    }
    free(state);
}

static void read_skeleton(Rd *r, uint64_t sk) {
    ModelFile *m = r->m;
    gstruct(r, sk, MAGIC('F', 'S', 'K', 'L'), "the skeleton");
    const uint32_t flags = g32(r, sk + 4);
    const uint64_t bone_at = gptr(r, sk + 0x10), list_at = gptr(r, sk + 0x18), inv_at = gptr(r, sk + 0x20);
    const int nb = g16(r, sk + 0x38), smooth = g16(r, sk + 0x3A), rigid = g16(r, sk + 0x3C);
    if (r->bad) return;
    if ((flags & 0x7000) == 0x1000) m->euler = 1;
    else if (flags & 0x7000) {
        fail(r, "the skeleton's rotation mode 0x%x is not Euler angles or quaternions", flags & 0x7000);
        return;
    }
    m->bones = pool_array(r, (size_t)nb, sizeof *m->bones);
    for (int i = 0; i < nb && !r->bad; i++) {
        const uint64_t o = bone_at + 0x58 * (uint64_t)i;
        ModelBone *b = &m->bones[i];
        b->name = pool_str(r, o);
        b->parent = (int16_t)g16(r, o + 0x22);
        b->smooth_index = (int16_t)g16(r, o + 0x24);
        b->rigid_index = (int16_t)g16(r, o + 0x26);
        b->flags = g32(r, o + 0x2C);
        for (int k = 0; k < 3; k++) b->scale[k] = gf(r, o + 0x30 + 4 * (uint64_t)k), b->translate[k] = gf(r, o + 0x4C + 4 * (uint64_t)k);
        for (int k = 0; k < 4; k++) b->rotate[k] = gf(r, o + 0x3C + 4 * (uint64_t)k);
        if (!r->bad && (b->parent < -1 || b->parent >= nb || b->smooth_index < -1 || b->smooth_index >= smooth + rigid || b->rigid_index < -1 || b->rigid_index >= smooth + rigid))
            fail(r, "the bone %d names a parent or a matrix beyond the skeleton's (%d bones, %d matrices)", i, nb, smooth + rigid);
    }
    m->bone_n = nb;
    m->palette_n = smooth + rigid, m->smooth_n = smooth;
    m->palette = pool_array(r, (size_t)m->palette_n, sizeof *m->palette);
    for (int k = 0; k < m->palette_n && !r->bad; k++) {
        m->palette[k] = g16(r, list_at + 2 * (uint64_t)k);
        if (!r->bad && m->palette[k] >= nb) fail(r, "the matrix %d is the bone %u of %d", k, m->palette[k], nb);
    }
    if (smooth && !r->bad) {
        if (!inv_at) fail(r, "the skeleton has %d smooth matrices and no inverse matrices", smooth);
        m->inverse = pool_array(r, (size_t)smooth * 12, sizeof *m->inverse);
        for (int k = 0; k < smooth * 12 && !r->bad; k++) m->inverse[k] = gf(r, inv_at + 4 * (uint64_t)k);
    }
    if (!r->bad) bone_worlds(r, m->bones, nb, m->euler);
}

/* ---- the shapes */

static void read_shape(Rd *r, uint64_t o, ModelShape *s, uint64_t vbs, int nvb, int nmat) {
    const ModelFile *m = r->m;
    gstruct(r, o, MAGIC('F', 'S', 'H', 'P'), "a shape");
    s->flags = g32(r, o + 4) & 0x10 ? MODEL_SHAPE_MESHLETS : 0;
    s->name = pool_str(r, o + 8);
    const uint64_t mesh_at = gptr(r, o + 0x18), skin_at = gptr(r, o + 0x20), box_at = gptr(r, o + 0x38), sphere_at = gptr(r, o + 0x40);
    s->material = g16(r, o + 0x52);
    s->bone = g16(r, o + 0x54);
    const int vb = g16(r, o + 0x56), skins = g16(r, o + 0x58), lods = g8(r, o + 0x5B);
    s->influences = g8(r, o + 0x5A);
    if (r->bad) return;
    if (s->material >= nmat || s->bone >= m->bone_n || vb >= nvb) {
        fail(r, "the shape %s names a material, bone or vertex buffer that is not there", s->name);
        return;
    }
    if (!(s->flags & MODEL_SHAPE_MESHLETS)) {   /* (a meshlet shape's vertex buffer is an empty slot: its vertices are in its meshlets) */
        const uint64_t v = vbs + 0x58 * (uint64_t)vb;
        gstruct(r, v, MAGIC('F', 'V', 'T', 'X'), "a vertex buffer");
        s->vertex_count = g32(r, v + 0x50);
    }
    if (skins) {
        if (!skin_at) fail(r, "the shape %s has a skin list and no list", s->name);
        uint16_t *list = pool_array(r, (size_t)skins, sizeof *list);
        for (int k = 0; k < skins && !r->bad; k++) {
            list[k] = g16(r, skin_at + 2 * (uint64_t)k);
            if (!r->bad && list[k] >= m->bone_n) fail(r, "the shape %s skins with the bone %u of %d", s->name, list[k], m->bone_n);
        }
        s->skin_count = skins, s->skin_bones = list;
    }
    /* the levels of detail: a mesh each (0x38 bytes: its sub-meshes at +0x34, its index count at +0x2C); the bounds are one box
       for each sub-mesh and then one for the mesh, level after level. A meshlet shape has no levels and one box */
    const int meshlets = s->flags & MODEL_SHAPE_MESHLETS;
    const int nbox = meshlets ? 1 : lods;
    uint32_t *counts = meshlets ? NULL : pool_array(r, (size_t)lods, sizeof *counts);
    ModelBox *boxes = box_at ? pool_array(r, (size_t)(nbox ? nbox : 0), sizeof *boxes) : NULL;
    if (r->bad) return;
    uint64_t cursor = 0;   /* (the box the next level starts at) */
    if (!meshlets && lods && !mesh_at) fail(r, "the shape %s has levels of detail and no meshes", s->name);
    for (int l = 0; l < lods && !meshlets && !r->bad; l++) {
        const uint64_t mo = mesh_at + 0x38 * (uint64_t)l;
        counts[l] = g32(r, mo + 0x2C);
        const uint32_t subs = g32(r, mo + 0x34);
        if (!box_at || r->bad) continue;
        if (subs >= r->n / 24) {
            fail(r, "the shape %s has %u sub-meshes in a level", s->name, subs);
            break;
        }
        cursor += subs;   /* (the mesh's own box is the last of its level) */
        const uint64_t b = box_at + 24 * cursor++;
        for (int k = 0; k < 3; k++) boxes[l].center[k] = gf(r, b + 4 * (uint64_t)k), boxes[l].extent[k] = gf(r, b + 12 + 4 * (uint64_t)k);
    }
    if (meshlets && box_at)
        for (int k = 0; k < 3; k++) boxes[0].center[k] = gf(r, box_at + 4 * (uint64_t)k), boxes[0].extent[k] = gf(r, box_at + 12 + 4 * (uint64_t)k);
    if (!meshlets && lods) s->index_count = counts[0];
    s->lod_count = meshlets ? 0 : lods, s->lod_index_counts = counts;
    if (boxes && nbox) s->has_box = 1, s->box = boxes[0], s->lod_boxes = boxes;
    if (sphere_at) {
        s->has_sphere = 1;
        for (int k = 0; k < 4; k++) s->sphere[k] = gf(r, sphere_at + 4 * (uint64_t)k);
    }
}

/* ---- the materials */

static int is_text(const char *a, const char *b) { return a && !strcmp(a, b); }

/* a render info's values as text: numbers in %g, joined by spaces, at most 255 bytes */
static const char *render_text(Rd *r, uint64_t at, int type, unsigned count) {
    char buf[256];
    size_t used = 0;
    buf[0] = 0;
    for (unsigned j = 0; j < count && !r->bad && used < sizeof buf - 1; j++) {
        char one[64];
        const uint8_t *p;
        size_t len;
        if (type == 0) snprintf(one, sizeof one, "%d", (int)g32(r, at + 4 * (uint64_t)j));
        else if (type == 1) snprintf(one, sizeof one, "%g", (double)gf(r, at + 4 * (uint64_t)j));
        else if (str_view(r, at + 8 * (uint64_t)j, &p, &len)) snprintf(one, sizeof one, "%.*s", (int)(len > 60 ? 60 : len), (const char *)p);
        else break;
        used += (size_t)snprintf(buf + used, sizeof buf - used, "%s%s", j ? " " : "", one);
        if (used > sizeof buf - 1) used = sizeof buf - 1;
    }
    char *s = pool_alloc(r, strlen(buf) + 1);
    if (s) memcpy(s, buf, strlen(buf) + 1);
    return s ? s : "";
}

static void read_options(Rd *r, uint64_t sa, uint64_t si, ModelMaterial *mat) {
    const uint64_t dict = gptr(r, sa + 0x40), bits = gptr(r, si + 0x28), choices = gptr(r, si + 0x30), table = gptr(r, si + 0x38);
    const int bit_n = g16(r, si + 0x46), n = g16(r, si + 0x48), names = dict_count(r, dict);
    if (r->bad || !n) return;
    if (bit_n > n || (!table && n > names) || (bit_n && !bits) || (n > bit_n && !choices)) {
        fail(r, "the material %s lists %d options (%d of them bits) in a list of %d", mat->name, n, bit_n, names);
        return;
    }
    ModelOption *opt = pool_array(r, (size_t)n, sizeof *opt);
    for (int k = 0; k < n && !r->bad; k++) {
        /* (an option's place in the shader's dictionary is its entry in the table, or its own number when the file has none) */
        const int at = table ? g16(r, table + 2 * (uint64_t)k) : k;
        if (!r->bad && at >= names) {
            fail(r, "the material %s has an option that is the entry %d of %d", mat->name, at, names);
            break;
        }
        const uint8_t *p;
        size_t len;
        if (!str_view(r, dict_field(dict, at), &p, &len)) break;
        opt[k].emission = emission_name(p, len);
        char *nm = pool_alloc(r, len + 1);
        if (!nm) break;
        memcpy(nm, p, len), nm[len] = 0;
        opt[k].name = nm;
        if (k < bit_n) opt[k].value = (g64(r, bits + 8 * (uint64_t)(k / 64)) >> (k % 64)) & 1 ? "1" : "0";
        else opt[k].value = pool_str(r, choices + 8 * (uint64_t)(k - bit_n));
    }
    mat->option_count = r->bad ? 0 : n, mat->options = opt;
    for (int k = 0; k < mat->option_count; k++)
        if (!strcmp(opt[k].name, "ns_enable_emission")) mat->emission_option = atoi(opt[k].value);
}

static void read_params(Rd *r, uint64_t sa, uint64_t o, ModelMaterial *mat) {
    const uint64_t list = gptr(r, sa + 0x20), values = gptr(r, o + 0x58);
    const int n = g16(r, sa + 0x4A);
    if (r->bad || !n) return;
    if (!list || !values) {
        fail(r, "the material %s has parameters and no list or values for them", mat->name);
        return;
    }
    ModelParam *kept = NULL;
    int count = 0;
    for (int k = 0; k < n && !r->bad; k++) {
        const uint64_t e = list + 24 * (uint64_t)k;
        const uint8_t *p;
        size_t len;
        if (!str_view(r, e + 8, &p, &len)) break;
        if (!emission_name(p, len)) continue;
        if (!kept) kept = pool_array(r, (size_t)n, sizeof *kept);   /* (most materials keep three or four of them) */
        if (!kept) break;
        ModelParam *q = &kept[count++];
        char *nm = pool_alloc(r, len + 1);
        if (!nm) break;
        memcpy(nm, p, len), nm[len] = 0;
        q->name = nm;
        const uint64_t at = values + g16(r, e + 16);
        const unsigned type = g16(r, e + 18);
        if (type <= 3) q->kind = MODEL_PARAM_BOOL, q->count = (int)type + 1;
        else if (type <= 7) q->kind = MODEL_PARAM_INT, q->count = (int)type - 3;
        else if (type <= 11) q->kind = MODEL_PARAM_UINT, q->count = (int)type - 7;
        else if (type <= 15) q->kind = MODEL_PARAM_FLOAT, q->count = (int)type - 11;
        else q->kind = MODEL_PARAM_OTHER;
        for (int j = 0; j < q->count && !r->bad; j++) {
            if (q->kind == MODEL_PARAM_FLOAT) q->f[j] = gf(r, at + 4 * (uint64_t)j);
            else q->i[j] = (int32_t)g32(r, at + 4 * (uint64_t)j);
        }
    }
    mat->param_count = r->bad ? 0 : count, mat->params = kept;
}

static void read_render(Rd *r, uint64_t sa, uint64_t o, ModelMaterial *mat) {
    const uint64_t list = gptr(r, sa + 0x10), data = gptr(r, o + 0x40), counts = gptr(r, o + 0x48), offsets = gptr(r, o + 0x50);
    const int n = g16(r, sa + 0x48);
    if (r->bad || !n) return;
    if (!list || !counts || !offsets || !data) {
        fail(r, "the material %s has render info and no list or values for it", mat->name);
        return;
    }
    ModelRenderInfo *ri = pool_array(r, (size_t)n, sizeof *ri);
    for (int k = 0; k < n && !r->bad; k++) {
        const uint64_t e = list + 16 * (uint64_t)k;
        ri[k].name = pool_str(r, e);
        const int type = g8(r, e + 8);
        const unsigned count = g16(r, counts + 2 * (uint64_t)k), off = g16(r, offsets + 2 * (uint64_t)k);
        if (!r->bad && type > 2) fail(r, "the render info %s has the type %d", ri[k].name, type);
        ri[k].value = r->bad ? "" : render_text(r, data + off, type, count);
    }
    mat->render_count = r->bad ? 0 : n, mat->render = ri;
}

static void read_material(Rd *r, uint64_t o, ModelMaterial *mat) {
    gstruct(r, o, MAGIC('F', 'M', 'A', 'T'), "a material");
    mat->name = pool_str(r, o + 8);
    mat->emission_option = -1;
    mat->archive = mat->shading_model = "";
    const uint64_t si = gptr(r, o + 0x10), tex_at = gptr(r, o + 0x20), samplers = gptr(r, o + 0x38);
    const int ntex = g8(r, o + 0xA3), nsamp = dict_count(r, samplers);
    uint64_t sa = si ? gptr(r, si) : 0;
    if (r->bad) return;
    if (nsamp > 0) {
        if (ntex && !tex_at) fail(r, "the material %s names textures and has no list of them", mat->name);
        ModelSampler *sm = pool_array(r, (size_t)nsamp, sizeof *sm);
        for (int k = 0; k < nsamp && !r->bad; k++) {
            sm[k].name = pool_str(r, dict_field(samplers, k));
            sm[k].texture = k < ntex ? pool_str(r, tex_at + 8 * (uint64_t)k) : "";
            sm[k].emission = model_sampler_is_emission(sm[k].name);
            mat->emission_samplers += sm[k].emission;
        }
        mat->sampler_count = r->bad ? 0 : nsamp, mat->samplers = sm;
    }
    if (!sa || r->bad) return;
    mat->archive = pool_str(r, sa);
    mat->shading_model = pool_str(r, sa + 8);
    read_options(r, sa, si, mat);
    read_params(r, sa, o, mat);
    read_render(r, sa, o, mat);
    const char *mode = model_material_render(mat, "gsys_render_state_mode"), *blend = model_material_render(mat, "gsys_render_state_blend_mode");
    const char *test = model_material_render(mat, "gsys_alpha_test_enable");
    mat->blend = is_text(blend, "color") || is_text(mode, "translucent") ? MODEL_BLENDED : is_text(test, "true") || is_text(mode, "mask") ? MODEL_CUTOUT : MODEL_OPAQUE;
}

const char *model_material_option(const ModelMaterial *mat, const char *name) {
    for (int i = 0; mat && i < mat->option_count; i++)
        if (!strcmp(mat->options[i].name, name)) return mat->options[i].value;
    return NULL;
}

const ModelParam *model_material_param(const ModelMaterial *mat, const char *name) {
    for (int i = 0; mat && i < mat->param_count; i++)
        if (!strcmp(mat->params[i].name, name)) return &mat->params[i];
    return NULL;
}

const char *model_material_render(const ModelMaterial *mat, const char *name) {
    for (int i = 0; mat && i < mat->render_count; i++)
        if (!strcmp(mat->render[i].name, name)) return mat->render[i].value;
    return NULL;
}

/* ---- the whole model */

static void model_union(ModelFile *m) {
    ModelBounds *b = &m->bounds;
    for (int i = 0; i < m->shape_n; i++) {
        const ModelShape *s = &m->shapes[i];
        if (!s->has_box) continue;
        static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        const float *w = s->influences == 0 ? m->bones[s->bone].world : identity;   /* (an unskinned shape's vertices are in its bone's space) */
        for (int k = 0; k < 3; k++) {
            const float c = w[k * 4] * s->box.center[0] + w[k * 4 + 1] * s->box.center[1] + w[k * 4 + 2] * s->box.center[2] + w[k * 4 + 3];
            const float e = fabsf(w[k * 4]) * s->box.extent[0] + fabsf(w[k * 4 + 1]) * s->box.extent[1] + fabsf(w[k * 4 + 2]) * s->box.extent[2];
            if (!b->found || c - e < b->min[k]) b->min[k] = c - e;
            if (!b->found || c + e > b->max[k]) b->max[k] = c + e;
        }
        b->found = 1;
        b->shapes++;
    }
}

static void read_model(Rd *r) {
    ModelFile *m = r->m;
    if (g32(r, 0) != MAGIC('F', 'R', 'E', 'S') && !r->bad) fail(r, "not a model container (no FRES magic)");
    if (r->bad) return;
    if (g8(r, 10) != 10) fail(r, "the container's version is %u.%u, not 10.x", g8(r, 10), g8(r, 9));
    if (g8(r, 0x0C) != 0xFF || g8(r, 0x0D) != 0xFE) fail(r, "the container is not little-endian");
    r->ids = (g8(r, 0xEE) & 2) != 0;
    const uint64_t models = gptr(r, 0x28);
    const int nmodels = g16(r, 0xDC);
    m->file_name = pool_str(r, 0x20);
    if (!r->bad && (!nmodels || !models)) fail(r, "the container has no model");
    if (r->bad) return;
    const uint64_t fm = gstruct(r, models, MAGIC('F', 'M', 'D', 'L'), "the model");
    m->name = pool_str(r, fm + 8);
    const uint64_t sk = gptr(r, fm + 0x18), vbs = gptr(r, fm + 0x20), shapes = gptr(r, fm + 0x28), mats = gptr(r, fm + 0x38);
    const int nvb = g16(r, fm + 0x68), nshape = g16(r, fm + 0x6A), nmat = g16(r, fm + 0x6C);
    if (!r->bad && !sk) fail(r, "the model has no skeleton");
    if (!r->bad && ((nvb && !vbs) || (nshape && !shapes) || (nmat && !mats))) fail(r, "the model has counts and no tables for them");
    if (r->bad) return;
    read_skeleton(r, sk);
    m->mats = pool_array(r, (size_t)nmat, sizeof *m->mats);
    for (int i = 0; i < nmat && !r->bad; i++) read_material(r, mats + 0xB0 * (uint64_t)i, &m->mats[i]);
    m->mat_n = r->bad ? 0 : nmat;
    m->shapes = pool_array(r, (size_t)nshape, sizeof *m->shapes);
    for (int i = 0; i < nshape && !r->bad; i++) read_shape(r, shapes + 0x60 * (uint64_t)i, &m->shapes[i], vbs, nvb, nmat);
    m->shape_n = r->bad ? 0 : nshape;
    if (!r->bad) model_union(m);
}

ModelFile *model_load_bytes(const uint8_t *d, size_t n, char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    ModelFile *m = calloc(1, sizeof *m);
    if (!m) {
        if (why && cap) snprintf(why, cap, "out of memory");
        return NULL;
    }
    const size_t limit = n < POOL_CAP / 16 ? n * 16 + ((size_t)1 << 20) : POOL_CAP;
    Rd r = {d, n, 0, m, limit, 0, why, cap};
    read_model(&r);
    if (r.bad) {
        model_free(m);
        return NULL;
    }
    return m;
}

static int plain_name(const char *s) {
    size_t len = s ? strlen(s) : 0;
    if (!len || len > 120) return 0;
    for (; *s; s++)
        if ((unsigned char)*s < 32 || *s == '/' || *s == '\\' || *s == ':') return 0;
    return 1;
}

ModelFile *model_load(const char *project, const char *model, char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    if (!plain_name(project) || !plain_name(model)) {
        if (why && cap) snprintf(why, cap, "the model's project or name is empty or not a file name");
        return NULL;
    }
    char rel[320];
    snprintf(rel, sizeof rel, "Model/%s.%s.bfres.zs", project, model);
    size_t n = 0, size = 0;
    uint8_t *file = romfs_read(rel, &n);
    if (!file) {
        if (why && cap) snprintf(why, cap, "%s is not there", rel);
        return NULL;
    }
    struct ZSTD_DDict_s *dd = zs_dict();
    uint8_t *d = dd ? romfs_unzstd(file, n, dd, &size) : NULL;
    free(file);
    if (!d) {
        if (why && cap) snprintf(why, cap, "%s is not a zstd frame of the model files' dictionary", rel);
        return NULL;
    }
    ModelFile *m = model_load_bytes(d, size, why, cap);
    free(d);
    return m;
}

/* ---- getters */

const char *model_name(const ModelFile *m) { return m ? m->name : ""; }
const char *model_file_name(const ModelFile *m) { return m ? m->file_name : ""; }
int model_shape_count(const ModelFile *m) { return m ? m->shape_n : 0; }
const ModelShape *model_shape(const ModelFile *m, int i) { return m && i >= 0 && i < m->shape_n ? &m->shapes[i] : NULL; }
int model_material_count(const ModelFile *m) { return m ? m->mat_n : 0; }
const ModelMaterial *model_material(const ModelFile *m, int i) { return m && i >= 0 && i < m->mat_n ? &m->mats[i] : NULL; }
int model_bone_count(const ModelFile *m) { return m ? m->bone_n : 0; }
const ModelBone *model_bone(const ModelFile *m, int i) { return m && i >= 0 && i < m->bone_n ? &m->bones[i] : NULL; }
int model_euler(const ModelFile *m) { return m ? m->euler : 0; }
int model_palette_count(const ModelFile *m) { return m ? m->palette_n : 0; }
int model_palette_smooth(const ModelFile *m) { return m ? m->smooth_n : 0; }
int model_palette_bone(const ModelFile *m, int k) { return m && k >= 0 && k < m->palette_n ? m->palette[k] : -1; }
const float *model_inverse_bind(const ModelFile *m, int k) { return m && m->inverse && k >= 0 && k < m->smooth_n ? m->inverse + 12 * k : NULL; }
ModelBounds model_bounds(const ModelFile *m) {
    ModelBounds none = {0};
    return m ? m->bounds : none;
}
