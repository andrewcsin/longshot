/* Render-target recipes (the Modding API spec's 6.3, as M10 builds it): a mod that lists "gfx.textures" may carry a
   recipe.json saying how large the renderer draws some of the game's render targets, as data:

     { "renderTargets": { "sunShadow": 2 } }

   Each name must be one of the renderer's own list of scalable targets (gpu/vk/mod_gfx.h: only targets the renderer or the
   host already sizes for a setting of their own), and each scale is taken as the largest size that target has which is not
   more than asked (mkwvk_target_level). The renderer applies it through that setting's own sizing, where the player left the
   setting at Auto (gpu/vk/vk_menu.cpp menu_shadow_res); a setting the player chose wins. Two mods sizing one target: the later
   in the list wins, and the log names both. For authors: docs/modding/textures.md#recipes; the rules:
   docs/dev/reference/architecture.md#render-target-recipes.

   Read once at the mods' start (host/mods.c, beside the texture packs); with no mod that has one, nothing is read but each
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

static int levels[MKWVK_TARGETS] = {-1};
static char owners[MKWVK_TARGETS][MKWVK_FX_MOD];
static int started;

static void reset(void) {
    for (int t = 0; t < MKWVK_TARGETS; t++) levels[t] = -1, owners[t][0] = 0;
}

/* One mod's recipe.json, text of len bytes: what it sizes taken (a later call wins a target an earlier one set) */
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
        if (strcmp(e->key, "renderTargets"))
            hos_log_at(MODRT_LOG_WARN, "recipes: %s: " RECIPE_FILE " has no field \"%.64s\" (renderTargets): left out", id, e->key);
    const ModJson *targets = mod_json_get(o, "renderTargets");
    if (!targets || targets->type != MOD_JSON_OBJECT) {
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

/* MkwVkHost version 36's gfx_recipe: any thread, after the start */
int modrt_gfx_recipe(int target, const char **mod) {
    if (!started || target < 0 || target >= MKWVK_TARGETS || levels[target] < 0) return -1;
    if (mod) *mod = owners[target];
    return levels[target];
}
