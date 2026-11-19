/* (longshot) The map editor's surfaces: the triangles of one shape (a material's mesh on an object), or of one connected piece of it, in the world, with the piece's boundary edges
   and facts, for the editor to highlight through its draw lists (MkwVkHost.editor_surface). Built on demand for the shape under the cursor or the selection, never all of a scene's
   meshes: host/oot_model_mesh.h loads a shape's mesh (median 13 us with the file open, 0.39 ms from the file layer) into a cache with a byte cap (64 MB, least recently used first).
   The result is a copy the renderer owns until it gives it back (hos_editor_surface_release): immutable, so it can be read on any thread. NOT for smooth-skinned shapes (the bind pose does
   not line up with the animated game) or meshlet shapes: those come back as "outline only" and the editor keeps the shape box, saying so in the tag. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../gpu/vk/vk_api.h"
#include "oot_model_mesh.h"

#define SURFACE_CACHE_BYTES (64ull << 20)
#define SURFACE_MAX_TRIS 6000          /* what is handed over: more is thinned by stride */
#define SURFACE_MAX_EDGE_TRIS 30000    /* the boundary is made only for a piece up to this many triangles */
#define SURFACE_FLAT 0.90f             /* "nearly flat": the area-weighted normal is at least this share of the area (the triangles' normals agree within about 25 degrees) */

static ModelMeshCache *g_cache;
static volatile long g_lock;
static void lock(void) { while (__atomic_test_and_set(&g_lock, __ATOMIC_ACQUIRE)) {} }
static void unlock(void) { __atomic_clear(&g_lock, __ATOMIC_RELEASE); }

static void to_world(const float *xf, const float *p, float *o) {
    o[0] = xf[0] * p[0] + xf[1] * p[1] + xf[2] * p[2] + xf[3];
    o[1] = xf[4] * p[0] + xf[5] * p[1] + xf[6] * p[2] + xf[7];
    o[2] = xf[8] * p[0] + xf[9] * p[1] + xf[10] * p[2] + xf[11];
}

typedef struct { int64_t key; uint32_t index; } QVert;
static int qcmp(const void *a, const void *b) {
    const QVert *x = (const QVert *)a, *y = (const QVert *)b;
    return x->key < y->key ? -1 : x->key > y->key ? 1 : 0;
}
typedef struct { uint64_t key; } Edge;
static int ecmp(const void *a, const void *b) {
    const uint64_t x = ((const Edge *)a)->key, y = ((const Edge *)b)->key;
    return x < y ? -1 : x > y ? 1 : 0;
}
static int64_t quant_key(const float *p) {   /* the position to half a millimetre, as one number (the weld of the pieces) */
    const int64_t x = llroundf(p[0] * 2000.0f), y = llroundf(p[1] * 2000.0f), z = llroundf(p[2] * 2000.0f);
    return (x * 73856093LL) ^ (y * 19349663LL) ^ (z * 83492791LL);
}

/* the boundary edges of the triangles `tris` (indices into mesh): edges used by one triangle only, by welded vertex; world segments */
static void boundary(const ModelMesh *m, const uint32_t *tris, uint32_t n, const float *xf, MkwVkSurface *out) {
    if (!n || n > SURFACE_MAX_EDGE_TRIS) return;
    uint32_t *welded = malloc(sizeof(uint32_t) * m->vertex_count);
    QVert *q = malloc(sizeof(QVert) * m->vertex_count);
    Edge *e = malloc(sizeof(Edge) * n * 3);
    if (!welded || !q || !e) return (void)(free(welded), free(q), free(e));
    for (uint32_t i = 0; i < m->vertex_count; i++) q[i].key = quant_key(m->pos + 3 * i), q[i].index = i;
    qsort(q, m->vertex_count, sizeof(QVert), qcmp);
    uint32_t id = 0;
    for (uint32_t i = 0; i < m->vertex_count; i++) {
        if (i && q[i].key != q[i - 1].key) id++;
        welded[q[i].index] = id;
    }
    uint32_t ne = 0;
    for (uint32_t t = 0; t < n; t++)
        for (int k = 0; k < 3; k++) {
            const uint32_t a = welded[m->tri[3 * tris[t] + (uint32_t)k]], b = welded[m->tri[3 * tris[t] + (uint32_t)((k + 1) % 3)]];
            if (a != b) e[ne].key = a < b ? ((uint64_t)a << 32 | b) : ((uint64_t)b << 32 | a), ne++;
        }
    qsort(e, ne, sizeof(Edge), ecmp);
    /* (an edge key appearing once is a boundary: find one vertex index for each welded id to place the segment) */
    uint32_t *rep = malloc(sizeof(uint32_t) * (id + 1));
    float *segs = malloc(sizeof(float) * 6 * (ne ? ne : 1));
    if (rep && segs) {
        for (uint32_t i = 0; i < m->vertex_count; i++) rep[welded[i]] = i;
        uint32_t ns = 0;
        for (uint32_t i = 0; i < ne;) {
            uint32_t j = i;
            while (j < ne && e[j].key == e[i].key) j++;
            if (j - i == 1) {
                to_world(xf, m->pos + 3 * rep[(uint32_t)(e[i].key >> 32)], segs + 6 * ns);
                to_world(xf, m->pos + 3 * rep[(uint32_t)(e[i].key & 0xffffffffu)], segs + 6 * ns + 3);
                ns++;
            }
            i = j;
        }
        out->segs = segs, out->seg_count = ns, segs = NULL;
    }
    free(segs), free(rep), free(welded), free(q), free(e);
}

/* The cursor's ray against the triangles of one shape (the see-through surfaces: water, translucent glass, decals write no depth, so the depth point lies behind them). xf as for
   hos_editor_surface; origin and a UNIT dir in the world. 1 on a hit with *t the distance along dir, *piece the piece it is in (-1 when the shape has none) and point the hit; 0 on no hit;
   -1 when the shape's mesh cannot be had (the reason in why: a meshlet shape, a skinned one) */
int hos_editor_ray(const char *project, const char *model, int shape, const float xf[12], const float origin[3], const float dir[3], float *t, int *piece, float point[3], char why[96]) {
    if (why) why[0] = 0;
    if (!project || !model || shape < 0 || !xf || !origin || !dir || !t || !piece || !point) {
        if (why) snprintf(why, 96, "no shape");
        return -1;
    }
    lock();
    if (!g_cache) g_cache = model_mesh_cache_new(SURFACE_CACHE_BYTES);
    char reason[96] = "";
    const ModelMeshEntry *entry = g_cache ? model_mesh_cache_get(g_cache, project, model, shape, 0, reason, sizeof reason) : NULL;
    if (!entry || entry->mesh.pose == MODEL_MESH_SMOOTH) {
        unlock();
        if (why) snprintf(why, 96, "%s", entry ? "skinned shape: no mesh in the bind pose" : (reason[0] ? reason : "no mesh"));
        return -1;
    }
    const ModelPieces *pieces = model_mesh_cache_pieces(g_cache, entry);
    ModelMeshHit hit;
    const int got = model_mesh_ray(&entry->mesh, pieces, xf, origin, dir, &hit);
    unlock();
    if (!got) return 0;
    *t = hit.t, *piece = hit.piece;
    for (int k = 0; k < 3; k++) point[k] = hit.point[k];
    return 1;
}

void hos_editor_surface_release(MkwVkSurface *s) {
    if (!s) return;
    free(s->tris), free(s->segs);
    memset(s, 0, sizeof *s);
}

/* The surface on a shape. xf: the model's space to the world (3x4, row by row). piece_request: -2 the piece nearest to `point` within `tol` metres, -1 the whole shape, 0 and more that piece.
   1 with out filled (found 1), or 0 with out->reason (found 0, outline_only 1 for a shape the mesh reader cannot give) */
int hos_editor_surface(const char *project, const char *model, int shape, const float xf[12], const float point[3], float tol, int piece_request, MkwVkSurface *out) {
    memset(out, 0, sizeof *out);
    if (!project || !model || shape < 0) return snprintf(out->reason, sizeof out->reason, "no shape"), 0;
    lock();
    if (!g_cache) g_cache = model_mesh_cache_new(SURFACE_CACHE_BYTES);
    char why[96] = "";
    const ModelMeshEntry *entry = g_cache ? model_mesh_cache_get(g_cache, project, model, shape, 0, why, sizeof why) : NULL;
    if (!entry) {
        unlock();
        out->outline_only = 1;
        return snprintf(out->reason, sizeof out->reason, "%s", why[0] ? why : "no mesh"), 0;
    }
    if (entry->mesh.pose == MODEL_MESH_SMOOTH) {   /* (a smooth-skinned shape: the bind pose is not the animated game's) */
        unlock();
        out->outline_only = 1;
        return snprintf(out->reason, sizeof out->reason, "skinned shape: outline only"), 0;
    }
    const ModelPieces *pieces = model_mesh_cache_pieces(g_cache, entry);
    if (!pieces || !pieces->count) {
        unlock();
        return snprintf(out->reason, sizeof out->reason, "no pieces"), 0;
    }
    const ModelMesh *m = &entry->mesh;
    int piece = piece_request;
    if (piece == -2) {
        ModelMeshHit hit;
        if (!model_mesh_nearest(m, pieces, xf, point, tol, &hit)) {
            unlock();
            return snprintf(out->reason, sizeof out->reason, "no triangle within %.2f m of the point", (double)tol), 0;
        }
        piece = hit.piece;
    }
    out->piece_count = pieces->count;
    uint32_t *list = NULL;
    uint32_t n = 0;
    if (piece >= 0 && piece < pieces->count) {
        const ModelPiece *pc = &pieces->piece[piece];
        n = pc->count;
        list = pieces->order + pc->first;
        out->piece = piece;
        out->area = model_piece_placed_area(m, pieces, piece, xf);   /* (in the WORLD: scale and mirroring of the placement included) */
        float unit[3];
        model_piece_unit_normal(pc, unit);
        const float len = sqrtf(pc->normal[0] * pc->normal[0] + pc->normal[1] * pc->normal[1] + pc->normal[2] * pc->normal[2]);
        out->flat = pc->area > 0 && len >= SURFACE_FLAT * pc->area;
        to_world(xf, pc->centre, out->centre);
        model_placed_normal(xf, unit, out->normal);   /* (the cofactor of the placement's 3x3: right for an uneven scale) */
        ModelPieceName name;
        model_piece_name(pieces, piece, &name);
        model_piece_name_text(&name, out->name, sizeof out->name);
    } else {   /* the whole shape: every triangle */
        n = m->tri_count;
        out->piece = -1;
    }
    const uint32_t stride = n > SURFACE_MAX_TRIS ? (n + SURFACE_MAX_TRIS - 1) / SURFACE_MAX_TRIS : 1;
    out->tris = malloc(sizeof(float) * 9 * (n / stride + 1));
    if (out->tris) {
        for (uint32_t i = 0; i < n; i += stride) {
            const uint32_t t = list ? list[i] : i;
            for (int k = 0; k < 3; k++) to_world(xf, m->pos + 3 * m->tri[3 * t + (uint32_t)k], out->tris + 9 * out->tri_count + 3 * k);
            out->tri_count++;
        }
    }
    if (piece >= 0) boundary(m, list, n, xf, out);
    out->found = 1;
    unlock();
    return 1;
}
