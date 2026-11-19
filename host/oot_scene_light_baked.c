/* (longshot) The baked light list of a scene (Bake/Light/<Scene>.bklight.zs): host/oot_scene_light.h, the records and their reading.
   The layout and what each float is (and how sure that is) are in docs/map-data.md, "The baked light list". */
#include "oot_scene_light.h"
#include "oot_scene_light_baked.h"
#include "oot_romfs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

size_t ZSTD_freeDDict(struct ZSTD_DDict_s *dict);   /* (zstd.h's: this file needs nothing else of it) */

#define BAKED_HEADER 20
static const uint8_t BAKED_FLOATS[3] = {7, 13, 15};   /* the records' floats: 28, 52 and 60 bytes */

static struct {
    SlBaked *rec[3];
    size_t n[3];
} B;

void slb_free(void) {
    for (int k = 0; k < 3; k++) free(B.rec[k]);
    memset(&B, 0, sizeof B);
}

static uint32_t rd_u32le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static float rd_f32le(const uint8_t *p) {
    const uint32_t u = rd_u32le(p);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* "BKLT", the version (1), the three counts, then the records: the file's size must be exactly what they say.
   1 read; 0 with why when it is not one; -1 out of memory */
static int parse(const uint8_t *d, size_t n, char *why, size_t cap) {
    if (n < BAKED_HEADER || memcmp(d, "BKLT", 4)) return snprintf(why, cap, "not a baked light list"), 0;
    if (rd_u32le(d + 4) != 1) return snprintf(why, cap, "baked light list version %u, not 1", rd_u32le(d + 4)), 0;
    uint64_t need = BAKED_HEADER;
    uint32_t count[3];
    for (int k = 0; k < 3; k++) count[k] = rd_u32le(d + 8 + 4 * k), need += (uint64_t)count[k] * BAKED_FLOATS[k] * 4;
    if (need != n) return snprintf(why, cap, "the baked light list's size is not its counts' (%llu, not %zu)", (unsigned long long)need, n), 0;
    size_t at = BAKED_HEADER;
    for (int k = 0; k < 3; k++) {
        B.rec[k] = calloc(count[k] ? count[k] : 1, sizeof(SlBaked));
        if (!B.rec[k]) return snprintf(why, cap, "out of memory"), -1;
        for (uint32_t i = 0; i < count[k]; i++) {
            SlBaked *r = &B.rec[k][i];
            r->kind = (uint8_t)k, r->n = BAKED_FLOATS[k];
            for (int j = 0; j < r->n; j++) r->raw[j] = rd_f32le(d + at + 4 * (size_t)j);
            at += 4 * (size_t)r->n;
        }
        B.n[k] = count[k];
    }
    return 1;
}

int slb_load(const char *scene, char *why, size_t cap) {
    char rel[300];
    size_t n = 0, dn = 0;
    slb_free();
    snprintf(why, cap, "the baked light list is not there or not a frame");
    snprintf(rel, sizeof rel, "Bake/Light/%s.bklight.zs", scene);
    struct ZSTD_DDict_s *dict = romfs_dict("zs.zsdic");
    uint8_t *packed = romfs_read(rel, &n), *d = packed && dict ? romfs_unzstd(packed, n, dict, &dn) : NULL;
    free(packed);
    if (dict) ZSTD_freeDDict(dict);
    const int ok = d ? parse(d, dn, why, cap) : 0;
    free(d);
    if (ok != 1) slb_free();
    return ok;
}

size_t sl_baked_count(int kind) { return kind >= 0 && kind < 3 ? B.n[kind] : 0; }
const SlBaked *sl_baked(int kind, size_t i) { return kind >= 0 && kind < 3 && i < B.n[kind] ? &B.rec[kind][i] : NULL; }

void sl_baked_reading(const SlBaked *b, SlBakedReading *o) {
    memset(o, 0, sizeof *o);
    o->kind = b->kind;
    const float *f = b->raw;
    memcpy(o->position, f, 3 * sizeof *f);
    if (b->kind == SL_BAKED_POINT) {
        memcpy(o->color, f + 3, 3 * sizeof *f);
        o->radius = f[6];
    } else if (b->kind == SL_BAKED_SPOT) {
        memcpy(o->direction, f + 3, 3 * sizeof *f);
        memcpy(o->color, f + 6, 3 * sizeof *f);
        o->inner_angle = f[9], o->outer_angle = f[10], o->radius = f[12];
    } else if (b->kind == SL_BAKED_RECT) {
        memcpy(o->axis_u, f + 3, 3 * sizeof *f);
        memcpy(o->axis_v, f + 6, 3 * sizeof *f);
        memcpy(o->color, f + 9, 3 * sizeof *f);
        o->extent[0] = f[12], o->extent[1] = f[13], o->weight = f[14];
        o->direction[0] = f[4] * f[8] - f[5] * f[7];   /* (the normal: axis_u x axis_v) */
        o->direction[1] = f[5] * f[6] - f[3] * f[8];
        o->direction[2] = f[3] * f[7] - f[4] * f[6];
    }
}
