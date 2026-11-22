/* Recipes (the Modding API spec's 6.3, as M10 builds it): a mod that lists "gfx.textures" may carry a recipe.json, data saying
   how the game's pictures are made bigger, with two parts, each optional:

     { "renderTargets": { "sunShadow": 2 },
       "upscale": { "model": { "url": "https://...", "sha256": "<64 hex>", "format": "onnx" }, "scale": 4,
                    "textures": ["*_Alb", "Tex/Grass*"], "settings": { "tile": 256, "overlap": 16, "alpha": "separate" } } }

   renderTargets: how large the renderer draws some of the game's render targets. Each name must be one of the renderer's own
   list of scalable targets (gpu/vk/mod_gfx.h: only targets the renderer or the host already sizes for a setting of their own),
   and each scale is taken as the largest size that target has which is not more than asked (mkwvk_target_level). The renderer
   applies it through that setting's own sizing, where the player left the setting at Auto (gpu/vk/vk_menu.cpp
   menu_shadow_res); a setting the player chose wins. Two mods sizing one target: the later in the list wins, and the log
   names both.

   upscale: an upscale pack as a recipe (decided 2026-11-16: a copy made from a game file is never distributed). The model
   may be any file, named by its address and its SHA-256, in a weight-only format (ONNX, safetensors: never one that can carry
   code); a runner the launcher ships downloads it, checks the hash, and runs it confined on the player's own textures. The
   game runs no model and fetches nothing: host/texture_packs.c writes the job for the runner and serves its results as the
   mod's textures (ModRtUpscale, modrt.h). Each mod's own; checked here, every refusal in the log.

   For authors: assets/modding/docs/textures.md#recipes and #upscale-recipes; the rules: docs/dev/reference/architecture.md#render-target-recipes.

   Read once at the mods' start (host/mods.c, before the texture packs); with no mod that has one, nothing is read but each
   mod's folder's recipe.json being absent. */
#include "modrt_internal.h"
#include "modrt.h"
#include "mod_json.h"
#include "../../gpu/vk/mod_gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RECIPE_FILE "recipe.json"
#define RECIPE_MAX ((size_t)64 << 10)
#define UPSCALE_MODS 64          /* mods with an upscale recipe at once */
#define UPSCALE_PATTERNS 256     /* a recipe's texture patterns */
#define PATTERN_BYTES 256
#define URL_BYTES 2048

static int levels[MKWVK_TARGETS] = {-1};
static char owners[MKWVK_TARGETS][MKWVK_FX_MOD];
static int started;

typedef struct {
    char mod[MKWVK_FX_MOD];
    char *url, *sha256, *format, *alpha;
    char **patterns;
    ModRtUpscale u;
} Upscale;
static Upscale *ups[UPSCALE_MODS];
static int nups;

static void up_free(Upscale *x) {
    if (!x) return;
    free(x->url), free(x->sha256), free(x->format), free(x->alpha);
    for (int i = 0; x->patterns && i < x->u.npatterns; i++) free(x->patterns[i]);
    free(x->patterns);
    free(x);
}

static void reset(void) {
    for (int t = 0; t < MKWVK_TARGETS; t++) levels[t] = -1, owners[t][0] = 0;
    for (int i = 0; i < nups; i++) up_free(ups[i]);
    nups = 0;
}

static char *dup(const char *s) {
    const size_t n = strlen(s);
    char *c = (char *)malloc(n + 1);
    if (c) memcpy(c, s, n + 1);
    return c;
}

static uint64_t fnv(uint64_t h, const char *s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001b3ull;
    return (h ^ '\n') * 0x100000001b3ull;
}

/* A https address with a host and no credentials, of printable ASCII with no space or backslash: 1 */
static int url_ok(const char *u) {
    const size_t n = strlen(u);
    if (n < 9 || n > URL_BYTES || strncmp(u, "https://", 8)) return 0;
    const char *host = u + 8, *end = host + strcspn(host, "/?#");
    if (end == host || memchr(host, '@', (size_t)(end - host))) return 0;
    for (const char *p = u; *p; p++)
        if ((unsigned char)*p <= ' ' || (unsigned char)*p >= 0x7F || *p == '\\') return 0;
    return 1;
}

static int hex64(const char *s) {
    if (strlen(s) != 64) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
    return 1;
}

/* A texture pattern: 1 to 256 bytes of a-z, A-Z, 0-9, '_', '-', '.', '/', '*', '?'; no empty, "." or ".." part */
static int pattern_ok(const char *p) {
    const size_t n = strlen(p);
    if (!n || n > PATTERN_BYTES || p[0] == '/' || p[n - 1] == '/') return 0;
    for (const char *c = p; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("_-./*?", *c)))
            return 0;
    for (const char *part = p; part;) {   /* (each part between '/': not "." or "..") */
        const char *slash = strchr(part, '/');
        const size_t len = slash ? (size_t)(slash - part) : strlen(part);
        if (!len || (len == 1 && part[0] == '.') || (len == 2 && part[0] == '.' && part[1] == '.')) return 0;
        part = slash ? slash + 1 : NULL;
    }
    return 1;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }
/* A glob (* any run, ? one character; any case) over all of s */
static int glob(const char *p, const char *s) {
    const char *star = NULL, *at = NULL;
    while (*s) {
        if (*p == '*') star = p++, at = s;
        else if (*p && (*p == '?' || lower(*p) == lower(*s))) p++, s++;
        else if (star) p = star + 1, s = ++at;
        else return 0;
    }
    while (*p == '*') p++;
    return !*p;
}

int modrt_upscale_match(const ModRtUpscale *u, const char *file, const char *name) {
    if (!u || !file || !name) return 0;
    char full[1200];
    size_t fl = strlen(file);
    if (fl >= 8 && !strcmp(file + fl - 8, ".bntx.zs")) fl -= 8;
    snprintf(full, sizeof full, "%.*s/%s", (int)fl, file, name);
    for (int i = 0; i < u->npatterns; i++)
        if (strchr(u->patterns[i], '/') ? glob(u->patterns[i], full) : glob(u->patterns[i], name)) return 1;
    return 0;
}

/* The upscale part of mod id's recipe (o: its value), checked: 1 taken, 0 refused (the log says why) */
static int read_upscale(const char *id, const ModJson *o) {
#define NO(...) return hos_log_at(MODRT_LOG_WARN, "recipes: " __VA_ARGS__), 0
    if (!o || o->type != MOD_JSON_OBJECT) NO("%s: " RECIPE_FILE "'s upscale is an object { model, scale, textures, settings? }", id);
    for (const ModJson *e = o->child; e; e = e->next)
        if (strcmp(e->key, "model") && strcmp(e->key, "scale") && strcmp(e->key, "textures") && strcmp(e->key, "settings"))
            NO("%s: upscale has no field \"%.64s\" (model, scale, textures, settings): not used", id, e->key);
    const ModJson *model = mod_json_get(o, "model"), *scale = mod_json_get(o, "scale"), *tex = mod_json_get(o, "textures"),
                  *settings = mod_json_get(o, "settings");
    if (!model || model->type != MOD_JSON_OBJECT) NO("%s: upscale.model is an object { url, sha256, format }: not used", id);
    for (const ModJson *e = model->child; e; e = e->next)
        if (strcmp(e->key, "url") && strcmp(e->key, "sha256") && strcmp(e->key, "format"))
            NO("%s: upscale.model has no field \"%.64s\" (url, sha256, format): not used", id, e->key);
    const ModJson *url = mod_json_get(model, "url"), *sha = mod_json_get(model, "sha256"), *fmt = mod_json_get(model, "format");
    if (!url || url->type != MOD_JSON_STRING || !url_ok(url->str))
        NO("%s: upscale.model.url is a https address (no user or password, at most %d bytes): not used", id, URL_BYTES);
    if (!sha || sha->type != MOD_JSON_STRING || !hex64(sha->str))
        NO("%s: upscale.model.sha256 is the model file's SHA-256, 64 lowercase hex digits: not used", id);
    if (!fmt || fmt->type != MOD_JSON_STRING || (strcmp(fmt->str, "onnx") && strcmp(fmt->str, "safetensors")))
        NO("%s: upscale.model.format is \"onnx\" or \"safetensors\": a model's weights only, never a format that can carry code "
           "(a pickle, .pt, .pth, .ckpt): not used", id);
    if (!scale || scale->type != MOD_JSON_NUMBER || (scale->num != 2 && scale->num != 3 && scale->num != 4))
        NO("%s: upscale.scale is 2, 3 or 4: not used", id);
    if (!tex || tex->type != MOD_JSON_ARRAY || !tex->count || tex->count > UPSCALE_PATTERNS)
        NO("%s: upscale.textures is a list of 1 to %d patterns of the textures' names (\"*_Alb\", \"Tex/Grass*\"): not used", id,
           UPSCALE_PATTERNS);
    for (const ModJson *e = tex->child; e; e = e->next)
        if (e->type != MOD_JSON_STRING || !pattern_ok(e->str))
            NO("%s: upscale.textures: \"%.64s\" is no pattern (a-z, A-Z, 0-9, _ - . / * ?; no leading '/', no \"..\"): not used", id,
               e->type == MOD_JSON_STRING ? e->str : "?");
    int tile = 256, overlap = 16;
    const char *alpha = "separate";
    if (settings) {
        if (settings->type != MOD_JSON_OBJECT) NO("%s: upscale.settings is an object { tile?, overlap?, alpha? }: not used", id);
        for (const ModJson *e = settings->child; e; e = e->next) {
            if (!strcmp(e->key, "tile")) {
                if (e->type != MOD_JSON_NUMBER || e->num != (int)e->num || e->num < 64 || e->num > 2048)
                    NO("%s: upscale.settings.tile is a whole number of px from 64 to 2048: not used", id);
                tile = (int)e->num;
            } else if (!strcmp(e->key, "overlap")) {
                if (e->type != MOD_JSON_NUMBER || e->num != (int)e->num || e->num < 0 || e->num > 128)
                    NO("%s: upscale.settings.overlap is a whole number of px from 0 to 128: not used", id);
                overlap = (int)e->num;
            } else if (!strcmp(e->key, "alpha")) {
                if (e->type != MOD_JSON_STRING || (strcmp(e->str, "model") && strcmp(e->str, "separate") && strcmp(e->str, "keep")))
                    NO("%s: upscale.settings.alpha is \"model\", \"separate\" or \"keep\": not used", id);
                alpha = e->str;
            } else {
                NO("%s: upscale.settings has no field \"%.64s\" (tile, overlap, alpha): not used", id, e->key);
            }
        }
    }
    if (overlap * 2 >= tile) NO("%s: upscale.settings.overlap is under half a tile: not used", id);
    for (int i = 0; i < nups; i++)
        if (!strcmp(ups[i]->mod, id)) NO("%s: a second upscale recipe of one mod: not used", id);
    if (nups >= UPSCALE_MODS) NO("%s: more than %d mods have an upscale recipe: this one is not used", id, UPSCALE_MODS);
    Upscale *x = (Upscale *)calloc(1, sizeof *x);
    if (!x || !(x->patterns = (char **)calloc((size_t)tex->count, sizeof *x->patterns))) {
        free(x);
        NO("%s: out of memory for its upscale recipe", id);
    }
    snprintf(x->mod, sizeof x->mod, "%s", id);
    x->url = dup(url->str), x->sha256 = dup(sha->str), x->format = dup(fmt->str), x->alpha = dup(alpha);
    int n = 0;
    for (const ModJson *e = tex->child; e; e = e->next) x->patterns[n++] = dup(e->str);
    x->u.npatterns = n;
    int ok = x->url && x->sha256 && x->format && x->alpha;
    for (int i = 0; i < n; i++) ok &= x->patterns[i] != NULL;
    if (!ok) {
        up_free(x);
        NO("%s: out of memory for its upscale recipe", id);
    }
    char num[64];
    uint64_t h = fnv(0xcbf29ce484222325ull, "longshot upscale recipe 1");
    h = fnv(fnv(fnv(h, x->url), x->sha256), x->format);
    snprintf(num, sizeof num, "%d %d %d", (int)scale->num, tile, overlap);
    h = fnv(fnv(h, num), x->alpha);
    for (int i = 0; i < n; i++) h = fnv(h, x->patterns[i]);
    x->u = (ModRtUpscale){x->url, x->sha256, x->format, (int)scale->num, tile, overlap, x->alpha, n,
                          (const char *const *)x->patterns, h};
    ups[nups++] = x;
    hos_log_at(MODRT_LOG_INFO, "recipes: %s: upscale %dx by the model %.12s... (%s), the textures of %d patterns: job %016llx",
               id, x->u.scale, x->sha256, x->format, n, (unsigned long long)h);
    return 1;
#undef NO
}

/* One mod's recipe.json, text of len bytes: what it sizes taken (a later call wins a target an earlier one set) and its
   upscale; the number of targets and upscales taken */
int modrt_recipe_read(const char *id, const char *text, size_t len) {
    if (!started) reset(), started = 1;
    char why[300];
    ModJson *o = mod_json_parse(text, len, why, sizeof why);
    int taken = 0;
    if (!o || o->type != MOD_JSON_OBJECT) {
        hos_log_at(MODRT_LOG_WARN, "recipes: %s: " RECIPE_FILE " is not a JSON object (%s): not used", id, o ? "" : why);
        goto done;
    }
    for (const ModJson *e = o->child; e; e = e->next)
        if (strcmp(e->key, "renderTargets") && strcmp(e->key, "upscale"))
            hos_log_at(MODRT_LOG_WARN, "recipes: %s: " RECIPE_FILE " has no field \"%.64s\" (renderTargets, upscale): left out", id,
                       e->key);
    const ModJson *targets = mod_json_get(o, "renderTargets"), *upscale = mod_json_get(o, "upscale");
    if (upscale) taken += read_upscale(id, upscale);
    if (!targets && !upscale)
        hos_log_at(MODRT_LOG_WARN, "recipes: %s: " RECIPE_FILE " has neither renderTargets nor upscale: not used", id);
    if (!targets) goto done;
    if (targets->type != MOD_JSON_OBJECT) {
        hos_log_at(MODRT_LOG_WARN, "recipes: %s: " RECIPE_FILE "'s renderTargets is to be an object of scales by target", id);
        goto done;
    }
    for (const ModJson *e = targets->child; e; e = e->next) {
        const int t = mkwvk_target_find(e->key);
        if (t < 0) {
            char known[200] = "";
            size_t n = 0;
            for (int k = 0; k < MKWVK_TARGETS && n < sizeof known - 40; k++)
                n += (size_t)snprintf(known + n, sizeof known - n, "%s%s", k ? ", " : "", mkwvk_target_names[k]);
            hos_log_at(MODRT_LOG_WARN, "recipes: %s: \"%.64s\" is no render target the renderer can size (it can: %s): left out",
                       id, e->key, known);
            continue;
        }
        const int level = e->type == MOD_JSON_NUMBER ? mkwvk_target_level(t, e->num) : -1;
        if (level < 0) {
            hos_log_at(MODRT_LOG_WARN, "recipes: %s: %s's scale is a number from 1 to 4: left out", id, e->key);
            continue;
        }
        if (levels[t] >= 0)
            hos_log_at(MODRT_LOG_INFO, "recipes: %s sizes %s too: the later in the list, %s, wins over %s", id, e->key, id,
                       owners[t]);
        levels[t] = level;
        snprintf(owners[t], sizeof owners[t], "%s", id);
        hos_log_at(MODRT_LOG_INFO, "recipes: %s: %s at %d (scale %g asked) where its setting is Auto", id, e->key,
                   mkwvk_target_pixels[t][level], e->num);
        taken++;
    }
done:
    mod_json_free(o);
    return taken;
}

void modrt_recipes_start(const char *const *ids, int n) {
    reset(), started = 1;
    for (int i = 0; i < n; i++) {
        char root[1024], why[300];
        if (!ids[i] || !modrt_content_root(ids[i], "gfx.textures", root, sizeof root)) continue;
        size_t len = 0;
        char *text = modrt_read_file(root, RECIPE_FILE, RECIPE_MAX, &len, why, sizeof why);
        if (!text) continue;   /* (no recipe: a texture pack alone) */
        modrt_recipe_read(ids[i], text, len);
        free(text);
    }
}

/* MkwVkHost version 37's gfx_recipe: any thread, after the start */
int modrt_gfx_recipe(int target, const char **mod) {
    if (!started || target < 0 || target >= MKWVK_TARGETS || levels[target] < 0) return -1;
    if (mod) *mod = owners[target];
    return levels[target];
}

int modrt_upscale_recipe(const char *id, ModRtUpscale *out) {
    for (int i = 0; id && i < nups; i++)
        if (!strcmp(ups[i]->mod, id)) {
            if (out) *out = ups[i]->u;
            return 1;
        }
    return 0;
}
