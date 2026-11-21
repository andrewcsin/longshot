/* (longshot) The game's models, read and renamed on the player's PC: host/bfres_edit.h has the rules. */
#include "bfres_edit.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

static uint32_t r16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t r32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t r64(const uint8_t *p) { return r32(p) | (uint64_t)r32(p + 4) << 32; }
static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void w64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

enum { FMAT_SIZE = 0xb0, BONE_SIZE = 0x58, MAX_MATERIALS = 4096, MAX_BONES = 4096, MAX_TEXTURES = 255 };

typedef struct {
    const uint8_t *b;
    size_t n;            /* (the header's file size, at most the bytes given) */
    uint64_t fmdl, fskl, mats, bones_at, str, pool_end, rlt;
    int nmat, nbones;
} Fres;

static int fits(const Fres *f, uint64_t at, uint64_t k) { return at <= f->n && f->n - at >= k; }
/* a string by its pointer (its u16 length, its bytes): 1 with it in out (NUL-ended) */
static int str_at(const Fres *f, uint64_t p, char *out, size_t cap) {
    if (!fits(f, p, 2)) return 0;
    const uint32_t len = r16(f->b + p);
    if (len >= cap || len > BFRES_NAME_MAX || !fits(f, p + 2, len + 1)) return 0;
    memcpy(out, f->b + p + 2, len), out[len] = 0;
    return strlen(out) == len;
}

static int open_fres(const uint8_t *b, size_t n, Fres *f, char *why, size_t cap) {
    memset(f, 0, sizeof *f);
    f->b = b, f->n = n;
    if (!b || n < 0x100 || memcmp(b, "FRES    ", 8)) return say(why, cap, "not a BFRES file");
    const uint32_t v = r32(b + 8);
    if (((v >> 16) & 0xff) != 10) return say(why, cap, "a BFRES of version %u.%u, not 10 (the game's are 10.4)", (v >> 16) & 0xff, (v >> 8) & 0xff);
    if (r16(b + 0xc) != 0xfeff) return say(why, cap, "a BFRES that is not little-endian");
    const uint32_t size = r32(b + 0x1c);
    if (size > n || size < 0x100) return say(why, cap, "a BFRES whose size field is past its end");
    f->n = size;
    if (r16(b + 0xdc) != 1) return say(why, cap, "a BFRES with %u models, not one", r16(b + 0xdc));
    f->fmdl = r64(b + 0x28);
    if (!fits(f, f->fmdl, 0x78) || memcmp(b + f->fmdl, "FMDL", 4)) return say(why, cap, "a BFRES whose model is past its end");
    f->fskl = r64(b + f->fmdl + 0x18), f->mats = r64(b + f->fmdl + 0x38), f->nmat = (int)r16(b + f->fmdl + 0x6c);
    if (f->nmat > MAX_MATERIALS || (f->nmat && !fits(f, f->mats, (uint64_t)FMAT_SIZE * f->nmat)))
        return say(why, cap, "a BFRES whose materials are past its end");
    for (int i = 0; i < f->nmat; i++)
        if (memcmp(b + f->mats + (uint64_t)FMAT_SIZE * i, "FMAT", 4)) return say(why, cap, "a BFRES whose material %d is not one", i);
    if (!fits(f, f->fskl, 0x40) || memcmp(b + f->fskl, "FSKL", 4)) return say(why, cap, "a BFRES with no skeleton");
    f->bones_at = r64(b + f->fskl + 0x10), f->nbones = (int)r16(b + f->fskl + 0x38);
    if (f->nbones > MAX_BONES || (f->nbones && !fits(f, f->bones_at, (uint64_t)BONE_SIZE * f->nbones)))
        return say(why, cap, "a BFRES whose bones are past its end");
    f->str = r64(b + 0xd0) - 0x14;   /* (the header names the pool's empty string, 0x14 into _STR) */
    if (r64(b + 0xd0) < 0x14 || !fits(f, f->str, 0x18) || memcmp(b + f->str, "_STR", 4)) return say(why, cap, "a BFRES with no string pool");
    f->pool_end = f->str + r32(b + 0xd8);
    f->rlt = r32(b + 0x18);
    if (!fits(f, f->rlt, 0x10) || memcmp(b + f->rlt, "_RLT", 4) || f->pool_end > f->rlt) return say(why, cap, "a BFRES with no relocation table");
    return 1;
}

int bfres_info(const uint8_t *b, size_t n, BfresInfo *o, char *why, size_t cap) {
    Fres f;
    if (!o || !open_fres(b, n, &f, why, cap)) return 0;
    memset(o, 0, sizeof *o);
    o->version = r32(b + 8), o->models = 1, o->materials = f.nmat, o->bones = f.nbones;
    if (!str_at(&f, r64(b + f.fmdl + 8), o->model, sizeof o->model)) return say(why, cap, "a BFRES whose model has no name");
    str_at(&f, r64(b + 0x20), o->file, sizeof o->file);
    o->textures = bfres_each_texture(b, n, NULL, NULL);
    if (o->textures < 0) return say(why, cap, "a BFRES whose materials' texture names are past its end");
    if (bfres_each_bone(b, n, NULL, NULL) < 0) return say(why, cap, "a BFRES whose bones' names are past its end");
    return 1;
}

/* the texture-name array of material i and its count: 1, 0 when it is past the file */
static int tex_array(const Fres *f, int i, uint64_t *arr, int *count) {
    const uint64_t m = f->mats + (uint64_t)FMAT_SIZE * i;
    *arr = r64(f->b + m + 0x20), *count = f->b[m + 0xa2];
    return !*count || fits(f, *arr, 8ull * *count);
}

int bfres_each_texture(const uint8_t *b, size_t n, int (*each)(const char *name, void *ctx), void *ctx) {
    Fres f;
    if (!open_fres(b, n, &f, NULL, 0)) return -1;
    char (*seen)[BFRES_NAME_MAX + 1] = (char (*)[BFRES_NAME_MAX + 1])malloc(sizeof *seen * MAX_TEXTURES);
    int ns = 0, stop = 0;
    if (!seen) return -1;
    for (int i = 0; i < f.nmat && !stop; i++) {
        uint64_t arr;
        int count;
        if (!tex_array(&f, i, &arr, &count)) return free(seen), -1;
        for (int t = 0; t < count && !stop; t++) {
            char s[BFRES_NAME_MAX + 1];
            if (!str_at(&f, r64(b + arr + 8ull * t), s, sizeof s)) return free(seen), -1;
            int dup = 0;
            for (int k = 0; k < ns && !dup; k++) dup = !strcmp(seen[k], s);
            if (dup) continue;
            if (ns == MAX_TEXTURES) return free(seen), -1;
            memcpy(seen[ns++], s, sizeof s);
            if (each) stop = each(s, ctx);
        }
    }
    free(seen);
    return ns;
}

int bfres_each_bone(const uint8_t *b, size_t n, int (*each)(const char *name, void *ctx), void *ctx) {
    Fres f;
    if (!open_fres(b, n, &f, NULL, 0)) return -1;
    for (int i = 0; i < f.nbones; i++) {
        char s[BFRES_NAME_MAX + 1];
        if (!str_at(&f, r64(b + f.bones_at + (uint64_t)BONE_SIZE * i), s, sizeof s)) return -1;
        if (each && each(s, ctx)) return i + 1;
    }
    return f.nbones;
}

/* ---- the relocation table */
typedef struct { uint64_t *v; int n; } Locs;
static int loc_cmp(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}
/* section 0's pointers (the file's own structures, relocated against its start): 1 with them sorted */
static int section0(const Fres *f, Locs *o, uint64_t *next, char *why, size_t cap) {
    const uint8_t *r = f->b + f->rlt;
    const uint32_t ns = r32(r + 8);
    if (!ns || ns > 64 || !fits(f, f->rlt + 0x10, 0x18ull * ns)) return say(why, cap, "a BFRES whose relocation table is past its end");
    const uint64_t eb = f->rlt + 0x10 + 0x18ull * ns;
    const uint8_t *s = r + 0x10;
    if (r64(s) || r32(s + 8)) return say(why, cap, "a BFRES whose first relocation section is not its start's");
    *next = f->rlt;   /* (the first section after the pool's that holds bytes: the GPU buffers) */
    for (uint32_t k = 1; k < ns; k++) {
        const uint8_t *t = s + 0x18 * k;
        if (r32(t + 0xc) && r32(t + 8) >= f->pool_end && r32(t + 8) < *next) *next = r32(t + 8);
    }
    const uint32_t ei = r32(s + 0x10), ec = r32(s + 0x14);
    if (!fits(f, eb + 8ull * ei, 8ull * ec)) return say(why, cap, "a BFRES whose relocation entries are past its end");
    o->n = 0, o->v = NULL;
    int cap_ = 0;
    /* (each pointer is 8 bytes of the file, inside it: no more of them than the file has room for, and an entry whose last
       one is past its end is refused before anything is kept) */
    const uint64_t most = f->n / 8 < (1u << 24) ? f->n / 8 : (1u << 24);
    for (uint32_t e = ei; e < ei + ec; e++) {
        const uint8_t *p = f->b + eb + 8ull * e;
        const uint32_t at = r32(p), structs = r16(p + 4), offs = p[6], pad = p[7];
        if (structs && offs && !fits(f, at + 8ull * ((uint64_t)(structs - 1) * (offs + pad) + offs - 1), 8)) {
            free(o->v), o->v = NULL;
            return say(why, cap, "a BFRES whose relocated pointers are past its end");
        }
        if ((uint64_t)o->n + (uint64_t)structs * offs > most) {
            free(o->v), o->v = NULL;
            return say(why, cap, "a BFRES whose relocation table names more pointers than the file holds");
        }
        for (uint32_t k = 0; k < structs; k++)
            for (uint32_t j = 0; j < offs; j++) {
                if (o->n == cap_) {
                    cap_ = cap_ ? cap_ * 2 : 1024;
                    uint64_t *g = (uint64_t *)realloc(o->v, sizeof *g * (size_t)cap_);
                    if (!g) return free(o->v), o->v = NULL, say(why, cap, "out of memory");   /* (o->v still the block) */
                    o->v = g;
                }
                o->v[o->n++] = at + 8ull * (k * (offs + pad) + j);
            }
    }
    qsort(o->v, (size_t)o->n, sizeof *o->v, loc_cmp);
    return 1;
}
static int relocated(const Locs *l, uint64_t at) { return bsearch(&at, l->v, (size_t)l->n, sizeof *l->v, loc_cmp) != NULL; }

int bfres_rename_textures(const uint8_t *b, size_t n, const char *const *from, const char *const *to, int count,
                          const char *file_name, uint8_t **out, size_t *out_n, char *why, size_t cap) {
    Fres f;
    if (!open_fres(b, n, &f, why, cap)) return 0;
    if (count < 0 || count > MAX_TEXTURES) return say(why, cap, "at most %d textures are renamed", MAX_TEXTURES);
    /* the strings added: each new name, then the file's */
    uint64_t add = 0;
    for (int k = 0; k <= count; k++) {
        const char *s = k < count ? to[k] : file_name;
        if (!s) continue;
        if (!*s || strlen(s) > BFRES_NAME_MAX) return say(why, cap, "a new name is 1 to %d bytes", BFRES_NAME_MAX);
        add += (2 + strlen(s) + 1 + 1) & ~1ull;
    }
    for (int k = 0; k < count; k++) {
        int used = 0;
        for (int i = 0; i < f.nmat && !used; i++) {
            uint64_t arr;
            int c;
            if (!tex_array(&f, i, &arr, &c)) return say(why, cap, "a material's texture names are past the file's end");
            for (int t = 0; t < c && !used; t++) {
                char s[BFRES_NAME_MAX + 1];
                used = str_at(&f, r64(b + arr + 8ull * t), s, sizeof s) && !strcmp(s, from[k]);
            }
        }
        if (!used) return say(why, cap, "the model's materials name no texture \"%.80s\"", from[k]);
    }
    Locs locs;
    uint64_t next;
    if (!section0(&f, &locs, &next, why, cap)) return 0;
    const uint64_t at0 = (f.pool_end + 1) & ~1ull;
    int room = at0 + add <= next;
    for (uint64_t i = f.pool_end; room && i < at0 + add; i++) room = !b[i];
    /* in the room: the pool's section and size grown over the new strings; else after everything, the table moved */
    const uint64_t at = room ? at0 : (f.rlt + 7) & ~7ull, new_rlt = room ? f.rlt : (at + add + 7) & ~7ull;
    const uint64_t shift = new_rlt - f.rlt, size = f.n + shift;
    uint8_t *o = (uint8_t *)calloc(1, (size_t)size);
    if (!o) return free(locs.v), say(why, cap, "out of memory");
    memcpy(o, b, (size_t)f.rlt);
    memcpy(o + new_rlt, b + f.rlt, (size_t)(f.n - f.rlt));
    uint64_t q = at, where[MAX_TEXTURES + 1];
    for (int k = 0; k <= count; k++) {
        const char *s = k < count ? to[k] : file_name;
        if (!s) continue;
        where[k] = q;
        w16(o + q, (uint32_t)strlen(s)), memcpy(o + q + 2, s, strlen(s));
        q += (2 + strlen(s) + 1 + 1) & ~1ull;
    }
    int ok = 1;
    for (int i = 0; ok && i < f.nmat; i++) {   /* the materials' references */
        uint64_t arr;
        int c;
        if (!tex_array(&f, i, &arr, &c)) {
            ok = say(why, cap, "a material's texture names are past the file's end");
            break;
        }
        for (int t = 0; ok && t < c; t++) {
            char s[BFRES_NAME_MAX + 1];
            if (!str_at(&f, r64(b + arr + 8ull * t), s, sizeof s)) continue;
            for (int k = 0; k < count; k++) {
                if (strcmp(s, from[k])) continue;
                if (!relocated(&locs, arr + 8ull * t)) ok = say(why, cap, "a material's texture name is not a pointer the file relocates");
                else w64(o + arr + 8ull * t, where[k]);
                break;
            }
        }
    }
    if (ok && file_name) {
        if (!relocated(&locs, 0x20)) ok = say(why, cap, "the file's name is not a pointer the file relocates");
        else w64(o + 0x20, where[count]), w32(o + 0x10, (uint32_t)(where[count] + 2));
    }
    if (ok && room) {   /* (the pool: its count of strings, its size, its section) */
        const uint64_t grow = at + add - f.pool_end;
        w32(o + f.str + 0x10, r32(b + f.str + 0x10) + (uint32_t)(count + !!file_name));
        w32(o + 0xd8, r32(b + 0xd8) + (uint32_t)grow);
        w32(o + new_rlt + 0x10 + 0xc, r32(b + f.rlt + 0x10 + 0xc) + (uint32_t)grow);
    } else if (ok) {   /* (the table moved: the header's offsets of it and of the end, its own, the sections after the end) */
        w32(o + 0x18, (uint32_t)new_rlt), w32(o + 0x1c, (uint32_t)size), w32(o + new_rlt + 4, (uint32_t)new_rlt);
        if (r64(b + f.str + 8) == f.rlt - f.str) w64(o + f.str + 8, new_rlt - f.str);
        const uint32_t ns = r32(b + f.rlt + 8);
        for (uint32_t k = 1; k < ns; k++) {
            uint8_t *t = o + new_rlt + 0x10 + 0x18 * k;
            if (r32(t + 8) >= f.rlt) w32(t + 8, r32(t + 8) + (uint32_t)shift);
        }
    }
    free(locs.v);
    if (!ok) return free(o), 0;
    *out = o, *out_n = (size_t)size;
    return 1;
}
