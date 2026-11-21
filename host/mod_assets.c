/* (longshot) A mod's textures and models made into the game's files on the player's PC: host/mod_assets.h has the rules. */
#include "mod_assets.h"
#include "bfres_edit.h"
#include "bntx_write.h"
#include "png_decode.h"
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
