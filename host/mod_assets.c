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
        char (*g)[128] = (char (*)[128])realloc(b->v, sizeof *g * (size_t)cap);
        if (!g || cap > 65536) return;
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
