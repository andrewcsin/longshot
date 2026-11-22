/* (longshot) A mod's textures and models made into the game's files on the player's PC: host/mod_assets.h has the rules. */
#include "mod_assets.h"
#include "bfres_edit.h"
#include "bntx_write.h"
#include "byml.h"
#include "png_decode.h"
#include "restbl.h"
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

/* the format of a skin's texture: the game texture's colour space (type 6 sRGB, else unorm) and the skin's encoding */
static uint32_t skin_format(const char *how, const BntxInfo *orig) {
    const int srgb = !orig || (orig->format & 0xff) == 6;
    if (!strcmp(how, "rgba8")) return srgb ? BNTX_RGBA8_SRGB : BNTX_RGBA8_UNORM;
    return srgb ? BNTX_BC7_SRGB : BNTX_BC7_UNORM;
}

int mod_assets_skin(const uint8_t *model, size_t model_n, const char *project, const char *fmdb, const ModContentSkin *s,
                    int count, ModAssetsRead *read, void *rctx, ModAssetsPut *put, void *pctx, char *why, size_t why_cap) {
    if (count < 1 || count > MOD_CONTENT_SKINS) return say(why, why_cap, "a skin has 1 to %d textures", MOD_CONTENT_SKINS);
    BfresInfo info;
    char bwhy[200];
    if (!bfres_info(model, model_n, &info, bwhy, sizeof bwhy)) return say(why, why_cap, "the copied model: %s", bwhy);
    const char *from[MOD_CONTENT_SKINS], *to[MOD_CONTENT_SKINS];
    char names[MOD_CONTENT_SKINS][160];
    for (int i = 0; i < count; i++) {
        if (snprintf(names[i], sizeof names[i], "%s_%d", project, i) >= (int)sizeof names[i]) return say(why, why_cap, "a skin's name is too long");
        from[i] = s[i].texture, to[i] = names[i];
    }
    /* the model's copy first: it says whether each texture is one the model names */
    char file_name[300];
    snprintf(file_name, sizeof file_name, "%s.%s", project, fmdb);
    uint8_t *copy = NULL;
    size_t copy_n = 0;
    if (!bfres_rename_textures(model, model_n, from, to, count, file_name, &copy, &copy_n, bwhy, sizeof bwhy))
        return say(why, why_cap, "the copied model (%s): %s", info.file, bwhy);
    int ok = 1;
    for (int i = 0; ok && i < count; i++) {
        char rel[400];
        size_t pn = 0, on = 0;
        snprintf(rel, sizeof rel, "Tex/%.127s.bntx", s[i].texture);
        uint8_t *orig = read(rel, &on, rctx), *png = read(s[i].file, &pn, rctx);
        BntxInfo oi;
        const int have = orig && bntx_info(orig, on, &oi);
        uint32_t w = 0, h = 0;
        char pwhy[200];
        uint8_t *rgba = png ? png_decode_rgba(png, pn, MOD_ASSETS_SIDE, &w, &h, pwhy, sizeof pwhy) : NULL;
        if (!png) ok = say(why, why_cap, "the skin's image for %s cannot be read", s[i].texture);
        else if (!rgba) ok = say(why, why_cap, "the skin's image for %s: %s", s[i].texture, pwhy);
        static const uint8_t rgba_comp[4] = {2, 3, 4, 5};
        uint8_t *bntx = NULL;
        size_t bn = 0;
        if (ok && !bntx_from_rgba(names[i], skin_format(s[i].format, have ? &oi : NULL), have ? oi.comp : rgba_comp, rgba, w, h,
                                  &bntx, &bn, pwhy, sizeof pwhy))
            ok = say(why, why_cap, "the skin's texture for %s: %s", s[i].texture, pwhy);
        snprintf(rel, sizeof rel, "Tex/%.150s.bntx", names[i]);
        if (ok && !put(rel, bntx, bn, pctx)) ok = say(why, why_cap, "%s cannot be written", rel);
        free(orig), free(png), free(rgba), free(bntx);
    }
    char rel[400];
    snprintf(rel, sizeof rel, "Model/%s.bfres", file_name);
    if (ok && !put(rel, copy, copy_n, pctx)) ok = say(why, why_cap, "%s cannot be written", rel);
    free(copy);
    return ok;
}

/* ---- a model a mod brings */
typedef struct { char (*v)[128]; int n, cap, stopped; int (*each)(const char *, void *); void *ctx; } Bones;
static void bone_add(Bones *b, const char *s) {
    if (b->stopped || !*s || strlen(s) >= 128 || strchr(s, '/') || strchr(s, '.')) return;   /* (a path, a file: no bone) */
    for (int i = 0; i < b->n; i++)
        if (!strcmp(b->v[i], s)) return;
    if (b->n == b->cap) {
        const int cap = b->cap ? b->cap * 2 : 64;
        if (cap > 65536) return;   /* (before the realloc: one made and not kept left the list freed, and freed again) */
        char (*g)[128] = (char (*)[128])realloc(b->v, sizeof *g * (size_t)cap);
        if (!g) return;
        b->v = g, b->cap = cap;
    }
    snprintf(b->v[b->n++], 128, "%s", s);
    if (b->each && b->each(s, b->ctx)) b->stopped = 1;
}
static void bones_walk(const BymlNode *v, const char *key, Bones *b, int depth) {
    if (!v || depth > BYML_DEPTH) return;
    if (v->type == BYML_STRING && key && strstr(key, "Bone") && strncmp(key, "Fmdb", 4)) bone_add(b, v->str);
    if (v->type == BYML_DICT)
        for (int i = 0; i < v->n; i++) bones_walk(v->items[i], v->keys[i], b, depth + 1);
    else if (v->type == BYML_ARRAY || v->type == BYML_HASH32 || v->type == BYML_HASH64)
        for (int i = 0; i < v->n; i++) bones_walk(v->items[i], key, b, depth + 1);   /* (a list's strings under its key) */
}
static void bones_member(const char *name, const uint8_t *data, size_t size, void *ctx) {
    const size_t n = strlen(name);
    if (!((n > 6 && !strcmp(name + n - 6, ".bgyml")) || (n > 5 && !strcmp(name + n - 5, ".byml")))) return;
    Byml doc;
    const char *why = NULL;
    if (!byml_read(data, size, &doc, &why)) return;
    bones_walk(doc.root, NULL, (Bones *)ctx, 0);
    byml_free(&doc);
}

int mod_assets_bones_named(const uint8_t *pack, size_t n, int (*each)(const char *bone, void *ctx), void *ctx) {
    Bones b = {NULL, 0, 0, 0, each, ctx};
    restbl_sarc_each(pack, n, bones_member, &b);
    free(b.v);
    return b.n;
}

typedef struct { const char *want; int found; } Find;
static int find_bone(const char *bone, void *ctx) {
    Find *f = (Find *)ctx;
    return f->found = !strcmp(bone, f->want);
}
typedef struct { const uint8_t *model; size_t n; char *missing; size_t cap; int count; } Need;
static int need_bone(const char *bone, void *ctx) {
    Need *k = (Need *)ctx;
    Find f = {bone, 0};
    bfres_each_bone(k->model, k->n, find_bone, &f);
    if (f.found) return 0;
    const size_t used = strlen(k->missing);
    if (used + strlen(bone) + 3 < k->cap) snprintf(k->missing + used, k->cap - used, "%s%s", used ? ", " : "", bone);
    k->count++;
    return 0;
}

typedef struct { int (*has)(const char *, void *); void *ctx; char missing[160]; } Tex;
static int need_texture(const char *name, void *ctx) {
    Tex *t = (Tex *)ctx;
    if (t->has && !t->has(name, t->ctx)) {
        snprintf(t->missing, sizeof t->missing, "%.150s", name);
        return 1;
    }
    return 0;
}

int mod_assets_model_check(const uint8_t *bfres, size_t n, const char *fmdb, int (*has_texture)(const char *name, void *ctx),
                           void *ctx, const uint8_t *pack, size_t pack_n, char *missing, size_t missing_cap, char *why,
                           size_t why_cap) {
    BfresInfo info;
    char bwhy[200];
    if (missing && missing_cap) missing[0] = 0;
    if (!bfres_info(bfres, n, &info, bwhy, sizeof bwhy)) return say(why, why_cap, "%s", bwhy);
    if (fmdb && strcmp(info.model, fmdb))
        return say(why, why_cap, "its model is named %.80s, not %.80s (the game finds it by the file's name)", info.model, fmdb);
    if (!info.bones) return say(why, why_cap, "its skeleton has no bones");
    Tex t = {has_texture, ctx, ""};
    bfres_each_texture(bfres, n, need_texture, &t);
    if (t.missing[0]) return say(why, why_cap, "its materials name the texture %s, which neither the mod nor the game has", t.missing);
    Need k = {bfres, n, missing, missing_cap, 0};
    if (pack && missing && missing_cap) mod_assets_bones_named(pack, pack_n, need_bone, &k);
    return 1;
}

/* ---- an animation file a mod brings */
static uint32_t r16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t r32(const uint8_t *p) { return r16(p) | r16(p + 2) << 16; }
static uint64_t r64(const uint8_t *p) { return r32(p) | (uint64_t)r32(p + 4) << 32; }
enum { FSKA_SIZE = 0x50, BONE_ANIM_SIZE = 0x38, CURVE_SIZE = 0x30 };
static int fits(size_t n, uint64_t at, uint64_t k) { return at <= n && n - at >= k; }
static int name_at(const uint8_t *b, size_t n, uint64_t p, char *out, size_t cap) {
    if (!fits(n, p, 2) || r16(b + p) >= cap || !fits(n, p + 2, r16(b + p))) return 0;
    memcpy(out, b + p + 2, r16(b + p)), out[r16(b + p)] = 0;
    return strlen(out) == r16(b + p);
}

int mod_assets_anim_check(const uint8_t *b, size_t n, const uint8_t *model, size_t model_n, int *anims, char *names,
                          size_t names_cap, char *missing, size_t missing_cap, char *why, size_t why_cap) {
    if (names && names_cap) names[0] = 0;
    if (missing && missing_cap) missing[0] = 0;
    if (!b || n < 0x100 || memcmp(b, "FRES    ", 8)) return say(why, why_cap, "not a BFRES file");
    if (((r32(b + 8) >> 16) & 0xff) != 10) return say(why, why_cap, "a BFRES of version %u, not 10", (r32(b + 8) >> 16) & 0xff);
    if (r32(b + 0x1c) > n) return say(why, why_cap, "a BFRES whose size field is past its end");
    n = r32(b + 0x1c);
    if (r16(b + 0xdc)) return say(why, why_cap, "a BFRES with a model in it: an animation file has none");
    const uint32_t count = r16(b + 0xe2);
    const uint64_t arr = r64(b + 0x58);
    if (!count || count > 4096 || !fits(n, arr, (uint64_t)FSKA_SIZE * count)) return say(why, why_cap, "a BFRES with no skeletal animations");
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *a = b + arr + (uint64_t)FSKA_SIZE * i;
        char nm[256];
        if (memcmp(a, "FSKA", 4) || !name_at(b, n, r64(a + 8), nm, sizeof nm)) return say(why, why_cap, "animation %u is not one", i);
        if (names && strlen(names) + strlen(nm) + 3 < names_cap && i < 16) snprintf(names + strlen(names), names_cap - strlen(names), "%s%s", i ? ", " : "", nm);
        const uint32_t nb = r16(a + 0x4c);
        const uint64_t ba = r64(a + 0x28);
        if (nb && !fits(n, ba, (uint64_t)BONE_ANIM_SIZE * nb)) return say(why, why_cap, "animation %s's bones are past the file's end", nm);
        for (uint32_t j = 0; j < nb; j++) {
            const uint8_t *bo = b + ba + (uint64_t)BONE_ANIM_SIZE * j;
            char bone[256];
            if (!name_at(b, n, r64(bo), bone, sizeof bone)) return say(why, why_cap, "animation %s's bone %u has no name", nm, j);
            const uint32_t curves = bo[0x2e];
            if (curves && !fits(n, r64(bo + 8), (uint64_t)CURVE_SIZE * curves)) return say(why, why_cap, "animation %s's curves are past the file's end", nm);
            for (uint32_t k = 0; k < curves; k++) {   /* (each curve's frames and keys inside the file) */
                const uint8_t *c = b + r64(bo + 8) + (uint64_t)CURVE_SIZE * k;
                const uint32_t fl = r16(c + 0x10), keys = r16(c + 0x12), ft = fl & 3, kt = (fl >> 2) & 3;
                const uint64_t fsz = ft == 0 ? 4 : ft == 1 ? 2 : 1, ksz = (kt == 0 ? 4 : kt == 1 ? 2 : 1) * (fl & 0x80 ? 4 : 2);
                if (ft == 3 || kt == 3 || !fits(n, r64(c), fsz * keys) || !fits(n, r64(c + 8), ksz * keys))
                    return say(why, why_cap, "animation %s's curve %u of %s is past the file's end", nm, k, bone);
            }
            if (!model || !missing) continue;
            Find f = {bone, 0};
            bfres_each_bone(model, model_n, find_bone, &f);
            if (f.found) continue;
            const size_t used = strlen(missing);
            int dup = 0;   /* (a bone once, though several animations move it) */
            for (const char *q = strstr(missing, bone); q && !dup; q = strstr(q + 1, bone))
                dup = (q == missing || q[-1] == ' ') && (q[strlen(bone)] == ',' || !q[strlen(bone)]);
            if (!dup && used + strlen(bone) + 3 < missing_cap) snprintf(missing + used, missing_cap - used, "%s%s", used ? ", " : "", bone);
        }
    }
    if (anims) *anims = (int)count;
    return 1;
}
