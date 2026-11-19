/* (longshot) The map-lights feed's ambient route and the scenes' settings files (host/map_lights_build.h). A scene's fixed ambient changes the
   hemisphere colours and intensity of the palettes the scene reaches; those palettes are shared with other scenes, so the scene gets copies
   of its own: palettes and time tables with new names in the palette pack, and a world parameter file of its own that names them; the scene's
   settings file (Banc/GameBancParam) names the world parameter file and the placement file of its own. */
#include "map_lights_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t r32(size_t v) { return (v + 31) & ~(size_t)31; }

void ml_plan_ambient_free(MlPlan *p) {
    for (size_t i = 0; i < p->nadds; i++) free(p->adds[i].data);
    free(p->adds), free(p->pack_bytes);
    ml_sarc_free(p->pack_files, p->npack);
}

static void note(MlPlan *p, const char *scene, const char *why) {
    ml_plan_say(p, "feed: %s: ambient: %s: left out", scene, why);
    p->st.skipped++;
}

/* "Work/WorldMgr/ResEnvPalette/Name.game__wm__ResEnvPalette.gyml" with `suffix` after the name: both the new reference and the file's name in the pack */
static int suffixed(const char *ref, const char *suffix, char *newref, size_t cap, char *pack_name, size_t pcap) {
    const char *slash = strrchr(ref, '/');
    const char *dot = slash ? strchr(slash, '.') : NULL;
    if (!slash || !dot || strncmp(ref, "Work/", 5)) return 0;
    const size_t head = (size_t)(dot - ref);
    if ((size_t)snprintf(newref, cap, "%.*s%s%s", (int)head, ref, suffix, dot) >= cap) return 0;
    if (!ml_plan_ref_rel(newref, pack_name, pcap)) return 0;
    return 1;
}

static int add_pack_file(MlPlan *p, const char *name, BymlWNode *tree) {
    size_t n;
    uint8_t *bytes = bymlw_write(tree, &n);
    if (!bytes) return p->oom = 1, 0;
    for (size_t i = 0; i < p->nadds; i++)
        if (!strcmp(p->adds[i].name, name)) {
            const int same = p->adds[i].n == n && !memcmp(p->adds[i].data, bytes, n);
            free(bytes);
            return same;   /* (a name taken by other bytes would be another ambient with the same tag) */
        }
    if (p->nadds == p->capadds) {
        const size_t cap = p->capadds ? p->capadds * 2 : 16;
        MlPackAdd *q = (MlPackAdd *)realloc(p->adds, cap * sizeof *q);
        if (!q) return free(bytes), p->oom = 1, 0;
        p->adds = q, p->capadds = cap;
    }
    MlPackAdd *a = &p->adds[p->nadds++];
    snprintf(a->name, sizeof a->name, "%s", name);
    a->data = bytes, a->n = n;
    return 1;
}

static BymlWNode *color_dict(MlPlan *p, const float c[3]) {
    BymlWNode *d = bymlw_dict(p->w);
    if (!d) return p->oom = 1, NULL;
    ml_plan_put(p, d, "R", bymlw_f32(p->w, c[0])), ml_plan_put(p, d, "G", bymlw_f32(p->w, c[1]));
    ml_plan_put(p, d, "B", bymlw_f32(p->w, c[2])), ml_plan_put(p, d, "A", bymlw_f32(p->w, 1.0f));
    return d;
}

/* A copy of the palette `ref` in the pack with the ambient: 1 and the new reference. A fixed palette (it has IsOverwriteHemiLightIntensity) only
   scales its intensity, and only where it overwrites the palette's own; a palette gets the colours and the scaled intensity */
static int copy_palette(MlPlan *p, const char *ref, const char *suffix, const MlAmbient *a, char *newref, size_t cap) {
    char pack_name[ML_REL_MAX], from[ML_REL_MAX];
    if (!*ref || !ml_plan_ref_rel(ref, from, sizeof from) || !suffixed(ref, suffix, newref, cap, pack_name, sizeof pack_name)) return 0;
    BymlWNode *t = ml_plan_flat_pack(p, from);
    if (!t) return 0;
    double old = 1.0;
    BymlWNode *hi = bymlw_get(t, "HemiLightIntensity");
    if (hi) bymlw_number(hi, &old);
    BymlWNode *over = bymlw_get(t, "IsOverwriteHemiLightIntensity");
    if (over) {
        if (!bymlw_flag(over) || !hi) return 0;   /* (this one leaves the palette's own: nothing of its to change) */
    } else {
        ml_plan_put(p, t, "HemiLightColorTop", color_dict(p, a->top));
        ml_plan_put(p, t, "HemiLightColorBottom", color_dict(p, a->bottom));
    }
    ml_plan_put(p, t, "HemiLightIntensity", bymlw_f32(p->w, (float)(old * a->intensity)));
    return add_pack_file(p, pack_name, t);
}

/* A copy of the time table `ref` whose palettes are our copies */
static int copy_table(MlPlan *p, const char *ref, const char *suffix, const MlAmbient *a, char *newref, size_t cap) {
    char pack_name[ML_REL_MAX], from[ML_REL_MAX];
    if (!*ref || !ml_plan_ref_rel(ref, from, sizeof from) || !suffixed(ref, suffix, newref, cap, pack_name, sizeof pack_name)) return 0;
    BymlWNode *t = ml_plan_flat_pack(p, from);
    BymlWNode *rows = bymlw_get(t, "TimeTableArray");
    if (!rows) return 0;
    unsigned changed = 0;
    for (size_t i = 0; i < bymlw_count(rows); i++) {
        BymlWNode *row = bymlw_at(rows, i);
        char pal[ML_REL_MAX];
        if (copy_palette(p, ml_plan_str(row, "EnvPalette"), suffix, a, pal, sizeof pal)) {
            ml_plan_put(p, row, "EnvPalette", bymlw_string(p->w, pal));
            changed++;
        }
    }
    return changed && add_pack_file(p, pack_name, t);
}

void ml_plan_ambient(MlPlan *p, const char *scene, const MlAmbient *a) {
    if (!(a->intensity >= 0.0f) || !(a->top[0] >= 0.0f) || !(a->top[1] >= 0.0f) || !(a->top[2] >= 0.0f) || !(a->bottom[0] >= 0.0f) || !(a->bottom[1] >= 0.0f) || !(a->bottom[2] >= 0.0f)) { note(p, scene, "a negative or non-finite value"); return; }
    char rel[ML_REL_MAX];
    snprintf(rel, sizeof rel, "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml", scene);
    BymlWNode *banc = ml_plan_flat(p, rel);
    const char *world_ref = ml_plan_str(banc, "WorldMgrName");
    BymlWNode *world = *world_ref && ml_plan_ref_rel(world_ref, rel, sizeof rel) ? ml_plan_flat(p, rel) : NULL;
    if (!world) { note(p, scene, "the scene's world parameter file is not there"); return; }
    ml_plan_flat_pack(p, "");   /* (reads the pack) */
    if (!p->pack_files) { note(p, scene, "the palette pack cannot be read"); return; }
    float key[7] = {a->top[0], a->top[1], a->top[2], a->bottom[0], a->bottom[1], a->bottom[2], a->intensity};
    char suffix[24], newref[ML_REL_MAX];
    snprintf(suffix, sizeof suffix, "_ML%08x", ml_murmur3(key, sizeof key));
    unsigned changed = 0;
    static const char *const tables[2] = {"BasePalette_Bluesky", "BasePalette_Cloudy"};
    for (int i = 0; i < 2; i++)
        if (copy_table(p, ml_plan_str(world, tables[i]), suffix, a, newref, sizeof newref)) ml_plan_put(p, world, tables[i], bymlw_string(p->w, newref)), changed++;
    static const char *const palettes[2] = {"DefaultEnvPalette", "IndoorFixedEnvPalette"};
    for (int i = 0; i < 2; i++)
        if (copy_palette(p, ml_plan_str(world, palettes[i]), suffix, a, newref, sizeof newref)) ml_plan_put(p, world, palettes[i], bymlw_string(p->w, newref)), changed++;
    BymlWNode *conds = bymlw_get(world, "ConditionEnvTimePalette");
    for (size_t c = 0; c < bymlw_count(conds); c++)
        for (int i = 0; i < 2; i++) {
            BymlWNode *cond = bymlw_at(conds, c);
            if (copy_table(p, ml_plan_str(cond, tables[i]), suffix, a, newref, sizeof newref)) ml_plan_put(p, cond, tables[i], bymlw_string(p->w, newref)), changed++;
        }
    if (!changed) { note(p, scene, "the world reaches no palette that has hemisphere values"); return; }
    char name[ML_REL_MAX], what[200];
    snprintf(name, sizeof name, "WorldMgr/WorldParam/%s_ML.game__wm__WorldParam.bgyml", scene);
    size_t n;
    uint8_t *bytes = bymlw_write(world, &n);
    if (!bytes) { p->oom = 1; return; }
    snprintf(what, sizeof what, "%s's own world parameters, %u palette or table references changed", scene, changed);
    ml_plan_add(p, name, bytes, n, 0, 0, (uint32_t)(r32(n) + 8192), what);
    snprintf(newref, sizeof newref, "Work/WorldMgr/WorldParam/%s_ML.game__wm__WorldParam.gyml", scene);
    ml_plan_own(p, scene, NULL, newref);
    p->st.ambient_scenes++;
    p->st.fed[ML_ROUTE_AMBIENT][0]++;
}

/* ---- the scenes' settings files */

typedef struct {
    char scene[80], parent[80];
    BymlWNode *tree;   /* its own keys, as the game's file has them (never changed) */
    size_t size;
    int loaded;
} Banc;

static BymlWNode *banc_tree(MlPlan *p, const char *scene, size_t *size) {
    char rel[ML_REL_MAX];
    snprintf(rel, sizeof rel, "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml", scene);
    size_t n;
    uint8_t *d = p->src.file ? p->src.file(p->src.user, rel, &n) : NULL;
    if (!d) return NULL;
    Byml b;
    BymlWNode *t = byml_open(&b, d, n) && byml_root(&b).type == BYML_DICT ? bymlw_import(p->w, &b, byml_root(&b)) : NULL;
    free(d);
    if (size) *size = n;
    return t;
}

static void scene_of_ref(const char *ref, char *out, size_t cap) {   /* "Work/Banc/GameBancParam/<Scene>.game__banc__GameBancParam.gyml" */
    const char *s = strrchr(ref, '/');
    s = s ? s + 1 : ref;
    size_t n = strcspn(s, ".");
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n), out[n] = 0;
}

typedef struct {
    char scene[80];
    char key[2][ML_REL_MAX];   /* the placement, the world: "" for none */
    int set[2];                /* the scene's own change (1) or a pin that keeps the old value (2) */
    char why[120];
} Plan;

static const char *const banc_keys[2] = {"LocationalLightScenePlacement", "WorldMgrName"};

/* Whether `scene` takes `key` from the settings file of `from` (another scene's): it has none of its own and no file between them does */
static int inherits_from(MlPlan *p, const char *scene, const char *from, const char *key) {
    char cur[80];
    snprintf(cur, sizeof cur, "%s", scene);
    for (int depth = 0; depth < 12; depth++) {
        if (depth && !strcmp(cur, from)) return 1;   /* (the file of ours: it will have the key) */
        BymlWNode *t = banc_tree(p, cur, NULL);
        if (!t || bymlw_get(t, key)) return 0;
        const char *parent = ml_plan_str(t, "$parent");
        if (!*parent) return 0;
        scene_of_ref(parent, cur, sizeof cur);
    }
    return 0;
}

/* The value `key` has for `scene` as the game's files give it: the nearest file up the chain that has it; NULL when none */
static const char *original_value(MlPlan *p, const char *scene, const char *key) {
    char cur[80];
    snprintf(cur, sizeof cur, "%s", scene);
    for (int depth = 0; depth < 12; depth++) {
        BymlWNode *t = banc_tree(p, cur, NULL);
        if (!t) return NULL;
        const char *v = bymlw_text(bymlw_get(t, key));
        if (v) return v;
        const char *parent = ml_plan_str(t, "$parent");
        if (!*parent) return NULL;
        scene_of_ref(parent, cur, sizeof cur);
    }
    return NULL;
}

static int banc_finish(MlPlan *p) {
    if (!p->nown) return 1;
    Plan *plans = (Plan *)calloc(p->nown * 4 + 64, sizeof *plans);
    size_t nplans = 0, cap = p->nown * 4 + 64;
    if (!plans) return p->oom = 1, 0;
    for (size_t i = 0; i < p->nown; i++) {   /* (the scenes' own changes first, each once) */
        Plan *pl = &plans[nplans++];
        snprintf(pl->scene, sizeof pl->scene, "%s", p->own[i].scene);
        snprintf(pl->key[0], sizeof pl->key[0], "%s", p->own[i].placement_ref), pl->set[0] = p->own[i].placement_ref[0] != 0;
        snprintf(pl->key[1], sizeof pl->key[1], "%s", p->own[i].world_ref), pl->set[1] = p->own[i].world_ref[0] != 0;
        snprintf(pl->why, sizeof pl->why, "names %s%s%s", pl->set[0] ? "its own placement file" : "", pl->set[0] && pl->set[1] ? " and " : "",
                 pl->set[1] ? "its own world parameters" : "");
    }
    char **names = NULL;
    const int listed = p->src.list ? p->src.list(p->src.user, "Banc/GameBancParam", &names) : 0;
    const size_t own_n = nplans;
    for (int li = 0; li < listed && names && names[li]; li++) {   /* (the other scenes that would take a changed key from a scene of ours) */
        char other[80];
        scene_of_ref(names[li], other, sizeof other);
        for (size_t o = 0; o < own_n && !p->oom; o++) {
            if (!strcmp(plans[o].scene, other)) continue;
            for (int k = 0; k < 2; k++) {
                if (!plans[o].set[k]) continue;
                size_t at = nplans;
                for (size_t q = 0; q < nplans; q++)
                    if (!strcmp(plans[q].scene, other)) at = q;
                if (at < nplans && plans[at].set[k]) continue;   /* (its own already: nothing to keep) */
                if (!inherits_from(p, other, plans[o].scene, banc_keys[k])) continue;
                if (at == nplans) {
                    if (nplans == cap) continue;
                    memset(&plans[nplans], 0, sizeof plans[nplans]);
                    snprintf(plans[nplans].scene, sizeof plans[nplans].scene, "%s", other);
                    nplans++;
                }
                if (plans[at].set[k]) continue;
                const char *old = original_value(p, other, banc_keys[k]);
                if (!old && k == 1) {
                    ml_plan_say(p, "feed: %s takes %s from %s, which the feed changes, and has no value to keep: it changes too", other, banc_keys[k], plans[o].scene);
                    continue;
                }
                snprintf(plans[at].key[k], sizeof plans[at].key[k], "%s", old ? old : "");
                plans[at].set[k] = 2;
                snprintf(plans[at].why, sizeof plans[at].why, "keeps the %s it took from %s", banc_keys[k], plans[o].scene);
            }
        }
    }
    for (int li = 0; li < listed && names && names[li]; li++) free(names[li]);
    free(names);
    for (size_t i = 0; i < nplans && !p->oom; i++) {
        Plan *pl = &plans[i];
        size_t old_n = 0;
        BymlWNode *t = banc_tree(p, pl->scene, &old_n);
        if (!t) {
            ml_plan_say(p, "feed: %s: the scene's settings file is not there: its own files are not named", pl->scene);
            continue;
        }
        for (int k = 0; k < 2; k++)
            if (pl->set[k]) ml_plan_put(p, t, banc_keys[k], bymlw_string(p->w, pl->key[k]));
        size_t n;
        uint8_t *bytes = bymlw_write(t, &n);
        if (!bytes) {
            p->oom = 1;
            break;
        }
        char rel[ML_REL_MAX], what[240];
        snprintf(rel, sizeof rel, "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml", pl->scene);
        snprintf(what, sizeof what, "settings file of %s: %s", pl->scene, pl->why);
        ml_plan_add(p, rel, bytes, n, 0, old_n, (uint32_t)(r32(n) + 12288), what);
    }
    free(plans);
    return !p->oom;
}

int ml_plan_ambient_finish(MlPlan *p) {
    if (p->nadds) {
        MlSarcFile *all = (MlSarcFile *)calloc(p->npack + p->nadds, sizeof *all);
        if (!all) return p->oom = 1, 0;
        for (size_t i = 0; i < p->npack; i++) all[i] = p->pack_files[i];
        for (size_t i = 0; i < p->nadds; i++) all[p->npack + i].name = p->adds[i].name, all[p->npack + i].data = p->adds[i].data, all[p->npack + i].n = p->adds[i].n, all[p->npack + i].align = 8;
        size_t n;
        uint8_t *bytes = ml_sarc_write(all, p->npack + p->nadds, &n);
        free(all);
        if (!bytes) return p->oom = 1, 0;
        char what[120];
        snprintf(what, sizeof what, "palette pack: %zu palettes and time tables added", p->nadds);
        ml_plan_add(p, p->pack_rel, bytes, n, 1, p->pack_n, (uint32_t)(r32(n) + 312), what);
    }
    return banc_finish(p);
}
