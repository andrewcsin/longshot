/* Permissions (Modding API spec 12.4): the module "longshot/permissions" (has, request, changed), what the player granted each
   mod, and the game's own prompt that asks.

   What a mod holds is its manifest's permissions and optional permissions that the player granted, kept in mods.json as the
   mod's "granted" list (host/mods.c writes it: modrt_grants_hook's save). The prompt asks, in the game's own words
   (lsapi_permissions' "told"), when:

     ENABLE   the player turns a script mod on in the Mods tab and has not granted everything its manifest requires: the
              switch waits for the answer (a yes grants them and turns it on, at the next start as every switch);
     START    a mod that is on waits at the start for permissions the player has not granted (turned on in mods.json or the
              launcher): a yes starts it at the next frame;
     UPDATE   the same for a mod that had a "granted" list: a new version asks for more ("an update that asks for more is
              asked about again");
     REQUEST  a running mod asks for one of its optional permissions (permissions.request): a yes grants it at once.

   A net:<origin> permission is one per origin: the bit LSAPI_PERM_NET_ORIGIN stands for "some origin" in a prompt's ask, and
   the origins themselves are kept beside the bits, per mod, as "net:<origin>" normalized (host/broker_net.h bnet_origin_of: a
   default port left out), at most ORIGINS (the manifest's cap, MOD_NET_MAX). One granted through the prompt or the Mods tab
   is the same grant as one mods.json lists: written to its "granted" list, read by the loader at every start and reload
   (modrt_perms_origin), and for a running mod given to longshot/net and the network engine at once (modnet_regrant), and
   taken back the same way.

   The prompt is drawn by the Insert menu (gpu/vk/vk_menu.cpp), above anything a mod can draw, and answered only by the
   player's own keys, mouse or controller (MkwVkHost.mod_prompt, mod_prompt_answer; version 45). The menu's thread answers
   and writes mods.json; the game's main thread applies an answer to the running mods at the next acquire phase
   (modrt_perms_frame: before the frame event, so a request's continuation already holds what it was given), and
   permissions.changed fires after update and settings.changed (modrt_perms_fire). Everything shared between the two threads
   is under one short spin lock. */
#include "modrt_internal.h"
#include "modrt.h"
#include "mod_json.h"
#include "ui.h"
#include "together.h"
#include "broker_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODS 256          /* mods whose grants are kept (every manifest mod of the list) */
#define PROMPTS 32        /* prompts waiting at once, all mods together */
#define PROMPTS_PER_MOD 4 /* prompts one mod may have waiting (each merges what it asks again) */
#define PROMPT_PROMISES 8 /* requests of one permission by one mod answered by one prompt */
#define SWITCHES 64       /* the Mods tab's switches waiting for the next frame */
#define ORIGINS 64        /* net:<origin> grants kept for one mod: the manifest's cap (MOD_NET_MAX), the engine's */
#define ORIGIN_NAME 320   /* "net:" and a normalized origin (BNET_ORIGIN_MAX), NUL included */
#define NET_BIT LSAPI_PERM_BIT(LSAPI_PERM_NET_ORIGIN)

typedef struct {
    char **v;             /* "net:<origin>" normalized, malloc'd */
    int n;
} Origins;

typedef struct {
    char id[136];
    lsapi_perm_bits granted;   /* bits of lsapi_permission (never LSAPI_PERM_NET_ORIGIN: the origins are below) */
    lsapi_perm_bits declined;  /* asked for at run time in this session and turned down: not asked again */
    Origins origins;      /* the net:<origin> permissions granted */
    Origins declined_origins;   /* the net:<origin> ones asked for at run time and turned down, this session */
    char unknown[512];    /* the names of its "granted" list this Longshot does not know, as JSON strings with a ',' before
                             each: kept in mods.json as they are (a newer launcher's) */
} Grants;

typedef struct {
    int kind;             /* MKWVK_PROMPT_* */
    uint32_t serial;      /* its own number, never 0: the menu's answer names it */
    char id[136];
    lsapi_perm_bits ask;  /* the permissions asked for (NET_BIT: net:<origin> ones) */
    int optional_k;       /* a REQUEST of a net:<origin>: its index in the manifest's optionalPermissions; else -1 (the
                             ENABLE, START and UPDATE prompts ask for the required origins not granted) */
    lsapi_promise promises[PROMPT_PROMISES];
    int npromises;
    int answered, allow;  /* the menu's answer, for the main thread */
} Prompt;

typedef struct {
    char id[136];
    int perm;             /* lsapi_permission */
    char origin[ORIGIN_NAME];   /* (perm LSAPI_PERM_NET_ORIGIN) which one */
    int on;
} Switch;

typedef struct {
    char id[136];
    char name[ORIGIN_NAME];     /* the permission's name: a bit's, or "net:<origin>" */
    int on;
} Changed;

static Grants grants[MODS];
static int ngrants;
static Prompt prompts[PROMPTS];
static int nprompts;
static uint32_t prompt_serial;
static Switch switches[SWITCHES];
static int nswitches;
static Changed changed_list[SWITCHES + PROMPTS];
static int nchanged;      /* (main thread only) */
static char lock;
static void (*save_hook)(const char *id, const char *granted_json);
static void (*enable_hook)(const char *id);

static void take(void) { while (__atomic_test_and_set(&lock, __ATOMIC_ACQUIRE)) {} }
static void give(void) { __atomic_clear(&lock, __ATOMIC_RELEASE); }

static int permission_index(const char *name, size_t len) {
    for (int p = 1; p < LSAPI_PERM_COUNT; p++)
        if (strlen(lsapi_permissions[p].name) == len && !memcmp(lsapi_permissions[p].name, name, len)) return p;
    return 0;
}

/* ---- net:<origin> permissions ---- */

/* name (len bytes) as "net:<origin>" normalized into out (ORIGIN_NAME): 1, or 0 when it is not one (net:* is a permission
   of its own, net:<origin> the template's name) */
static int origin_name(const char *name, size_t len, char *out) {
    char text[ORIGIN_NAME + 64];
    const char *rest = NULL;
    if (len <= 4 || len >= sizeof text || memcmp(name, "net:", 4) || (len == 5 && name[4] == '*')) return 0;
    memcpy(text, name, len);
    text[len] = 0;
    memcpy(out, "net:", 4);
    return bnet_origin_of(text + 4, out + 4, ORIGIN_NAME - 4, &rest) && !*rest;
}

static int origins_has(const Origins *o, const char *norm) {
    for (int i = 0; i < o->n; i++)
        if (!strcmp(o->v[i], norm)) return 1;
    return 0;
}

/* (under the lock, for a Grants' lists) added: 1 (or there already), 0 at ORIGINS or out of memory */
static int origins_add(Origins *o, const char *norm) {
    if (origins_has(o, norm)) return 1;
    if (o->n == ORIGINS) return 0;
    if (!o->v && !(o->v = (char **)calloc(ORIGINS, sizeof *o->v))) return 0;
    const size_t n = strlen(norm) + 1;
    if (!(o->v[o->n] = (char *)malloc(n))) return 0;
    memcpy(o->v[o->n++], norm, n);
    return 1;
}

static void origins_remove(Origins *o, const char *norm) {
    for (int i = 0; i < o->n; i++)
        if (!strcmp(o->v[i], norm)) {
            free(o->v[i]);
            memmove(&o->v[i], &o->v[i + 1], sizeof *o->v * (size_t)(o->n - i - 1));
            o->n--;
            return;
        }
}

static void origins_clear(Origins *o) {
    for (int i = 0; i < o->n; i++) free(o->v[i]);
    o->n = 0;
}

/* A running mod's origins as longshot/net and the engine use them (normalized, no "net:"): one added or taken back, and the
   engine told (modnet_regrant). The bit LSAPI_PERM_NET_ORIGIN while it has any */
static void running_origin(ModRt *m, const char *norm, int on) {
    const char *origin = norm + 4;
    int at = -1;
    for (int i = 0; i < m->norigins && at < 0; i++)
        if (!strcmp(m->origins[i], origin)) at = i;
    if (on && at < 0 && m->norigins < ORIGINS) {
        char **grown = (char **)realloc(m->origins, sizeof *grown * (size_t)(m->norigins + 1));
        if (!grown) return;
        m->origins = grown;
        const size_t n = strlen(origin) + 1;
        if (!(grown[m->norigins] = (char *)malloc(n))) return;
        memcpy(grown[m->norigins++], origin, n);
    } else if (!on && at >= 0) {
        free(m->origins[at]);
        memmove(&m->origins[at], &m->origins[at + 1], sizeof *m->origins * (size_t)(m->norigins - at - 1));
        m->norigins--;
    } else {
        return;
    }
    if (m->norigins) m->granted |= NET_BIT;
    else m->granted &= ~NET_BIT;
    modnet_regrant(m);
}

/* (under the lock) the mod's grants, made when missing; NULL when the table is full */
static Grants *grants_of(const char *id) {
    for (int i = 0; i < ngrants; i++)
        if (!strcmp(grants[i].id, id)) return &grants[i];
    if (ngrants == MODS) return NULL;
    Grants *g = &grants[ngrants++];
    memset(g, 0, sizeof *g);
    snprintf(g->id, sizeof g->id, "%s", id);
    return g;
}

/* (under the lock) the mod's "granted" list as mods.json keeps it: every permission it holds, its origins, then the names
   kept as they were. malloc'd; NULL when out of memory */
static char *granted_json(const Grants *g) {
    size_t cap = 64 + sizeof g->unknown + (size_t)g->origins.n * (ORIGIN_NAME + 3);
    for (int p = 1; p < LSAPI_PERM_COUNT; p++) cap += strlen(lsapi_permissions[p].name) + 3;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    size_t k = (size_t)snprintf(out, cap, "[");
    for (int p = 1; p < LSAPI_PERM_COUNT && k < cap; p++)
        if (p != LSAPI_PERM_NET_ORIGIN && (g->granted >> p & 1u))
            k += (size_t)snprintf(out + k, cap - k, "%s\"%s\"", k > 1 ? "," : "", lsapi_permissions[p].name);
    for (int i = 0; i < g->origins.n && k < cap; i++)   /* (normalized: no character JSON escapes) */
        k += (size_t)snprintf(out + k, cap - k, "%s\"%s\"", k > 1 ? "," : "", g->origins.v[i]);
    if (k < cap && g->unknown[0]) k += (size_t)snprintf(out + k, cap - k, "%s", k > 1 ? g->unknown : g->unknown + 1);
    if (k < cap) snprintf(out + k, cap - k, "]");
    return out;
}

/* Bits of a manifest's permissions (optional: its optionalPermissions) this Longshot has; net:<origin> ones are not bits */
static lsapi_perm_bits declared(const ModManifest *man, int optional) {
    lsapi_perm_bits bits = 0;
    char *const *list = optional ? man->optional_permissions : man->permissions;
    const int n = optional ? man->noptional_permissions : man->npermissions;
    for (int i = 0; i < n; i++) {
        const int p = permission_index(list[i], strlen(list[i]));
        if (p && p != LSAPI_PERM_NET_ORIGIN) bits |= LSAPI_PERM_BIT(p);
    }
    return bits;
}

/* (under the lock) the manifest's required net:<origin> permission i not granted: its normalized name in out, 1 */
static int origin_wanted(const Grants *g, const ModManifest *man, int i, char *out) {
    return origin_name(man->permissions[i], strlen(man->permissions[i]), out) && !(g && origins_has(&g->origins, out));
}

/* (under the lock) NET_BIT when a required net:<origin> of the manifest is not granted */
static lsapi_perm_bits origins_missing(const Grants *g, const ModManifest *man) {
    char norm[ORIGIN_NAME];
    for (int i = 0; i < man->npermissions; i++)
        if (origin_wanted(g, man, i, norm)) return NET_BIT;
    return 0;
}

/* ---- what the loader tells ---- */

void modrt_perms_listed(const char *id, const char *json) {
    take();
    Grants *g = grants_of(id);
    give();
    if (!g || !json) return;
    char why[64];
    ModJson *v = mod_json_parse(json, strlen(json), why, sizeof why);
    lsapi_perm_bits bits = 0;
    char unknown[sizeof g->unknown] = "";
    size_t k = 0;
    Origins listed = {NULL, 0};
    for (const ModJson *e = v && v->type == MOD_JSON_ARRAY ? v->child : NULL; e; e = e->next) {
        if (e->type != MOD_JSON_STRING) continue;
        char norm[ORIGIN_NAME];
        if (origin_name(e->str, strlen(e->str), norm)) {   /* (an origin's grant: kept normalized, at most ORIGINS) */
            if (!origins_add(&listed, norm))
                hos_log_at(MODRT_LOG_WARN, "mods: %s: mods.json grants more than %d origins: %s is left out", id, ORIGINS,
                           norm);
            continue;
        }
        const int p = permission_index(e->str, strlen(e->str));
        if (p) {
            if (p != LSAPI_PERM_NET_ORIGIN) bits |= LSAPI_PERM_BIT(p);   /* ("net:<origin>" itself grants no origin) */
            continue;
        }
        /* (kept as its own JSON text: the name as the file has it) */
        const size_t len = e->end - e->start;
        if (k + len + 2 < sizeof unknown) {
            unknown[k++] = ',';
            memcpy(unknown + k, json + e->start, len);
            k += len;
            unknown[k] = 0;
        }
    }
    mod_json_free(v);
    take();
    g->granted = bits;
    Origins old = g->origins;
    g->origins = listed;
    snprintf(g->unknown, sizeof g->unknown, "%s", unknown);
    give();
    origins_clear(&old);
    free(old.v);
}

/* (under the lock) a prompt queued, or merged into one that waits for the same mod and kind: 1, 0 when the queue is full
   (PROMPTS in all, PROMPTS_PER_MOD for the mod) or the prompt it merges into holds PROMPT_PROMISES requests already */
static int queue_prompt(int kind, const char *id, lsapi_perm_bits ask, int optional_k, lsapi_promise promise) {
    int mine = 0;
    for (int i = 0; i < nprompts; i++) {
        Prompt *p = &prompts[i];
        if (!p->answered && !strcmp(p->id, id)) mine++;
        if (p->answered || p->kind != kind || strcmp(p->id, id) ||
            (kind == MKWVK_PROMPT_REQUEST && (p->ask != ask || p->optional_k != optional_k)))
            continue;
        if (promise && p->npromises == PROMPT_PROMISES) return 0;
        p->ask |= ask;
        if (promise) p->promises[p->npromises++] = promise;
        return 1;
    }
    if (nprompts == PROMPTS || mine >= PROMPTS_PER_MOD) return 0;
    Prompt *p = &prompts[nprompts++];
    memset(p, 0, sizeof *p);
    p->kind = kind, p->ask = ask, p->optional_k = optional_k;
    if (!++prompt_serial) prompt_serial = 1;
    p->serial = prompt_serial;
    snprintf(p->id, sizeof p->id, "%s", id);
    if (promise) p->promises[p->npromises++] = promise;
    return 1;
}

void modrt_prompt_start(const char *id, lsapi_perm_bits missing, int update) {
    take();
    const int queued = queue_prompt(update ? MKWVK_PROMPT_UPDATE : MKWVK_PROMPT_START, id, missing, -1, 0);
    give();
    if (queued) hos_log_at(MODRT_LOG_INFO, "mods: %s: the game asks the player for the permissions it waits for", id);
    else hos_log_at(MODRT_LOG_WARN, "mods: %s: too many permission prompts wait: the game does not ask now (turn the mod off "
                    "and on in the Mods tab to be asked)", id);
}

lsapi_perm_bits modrt_perms_granted(const char *id) {
    take();
    const Grants *g = NULL;
    for (int i = 0; i < ngrants && !g; i++)
        if (!strcmp(grants[i].id, id)) g = &grants[i];
    const lsapi_perm_bits bits = g ? g->granted : 0;
    give();
    return bits;
}

int modrt_perms_origin(const char *id, const char *perm) {
    char norm[ORIGIN_NAME];
    if (!origin_name(perm, strlen(perm), norm)) return 0;
    take();
    int has = 0;
    for (int i = 0; i < ngrants && !has; i++)
        if (!strcmp(grants[i].id, id)) has = origins_has(&grants[i].origins, norm);
    give();
    return has;
}

/* ---- the API ---- */

/* Whether a running mod holds the origin (normalized "net:<origin>"): its own list, as longshot/net reads it */
static int mod_has_origin(const ModRt *m, const char *norm) {
    for (int i = 0; i < m->norigins; i++)
        if (!strcmp(m->origins[i], norm + 4)) return 1;
    return 0;
}

lsapi_status lsapi_impl_permissions_has(lsapi_ctx *ctx, lsapi_str permission, bool *out) {
    char norm[ORIGIN_NAME];
    if (origin_name(permission.ptr, permission.len, norm)) {
        *out = (ctx->mod->granted >> LSAPI_PERM_NET_ANY & 1u) || mod_has_origin(ctx->mod, norm);
        return LSAPI_OK;
    }
    const int p = permission_index(permission.ptr, permission.len);
    *out = p && p != LSAPI_PERM_NET_ORIGIN && (ctx->mod->granted >> p & 1u);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_permissions_request(lsapi_ctx *ctx, lsapi_str permission, lsapi_promise promise) {
    ModRt *m = ctx->mod;
    const ModManifest *man = modrt_manifest(m->id);
    int in_manifest = 0, optional_k = -1;
    for (int i = 0; man && i < man->noptional_permissions && !in_manifest; i++)
        if (strlen(man->optional_permissions[i]) == permission.len &&
            !memcmp(man->optional_permissions[i], permission.ptr, permission.len))
            in_manifest = 1, optional_k = i;
    for (int i = 0; man && i < man->npermissions && !in_manifest; i++)
        in_manifest = strlen(man->permissions[i]) == permission.len && !memcmp(man->permissions[i], permission.ptr, permission.len);
    if (!in_manifest) {
        modrt_message(ctx, "\"%.*s\" is not one of mod.json's optionalPermissions: a mod asks only for what its manifest "
                      "names", (int)(permission.len > 64 ? 64 : permission.len), permission.ptr);
        return LSAPI_E_ARGUMENT;
    }
    char norm[ORIGIN_NAME];
    const int origin = origin_name(permission.ptr, permission.len, norm);
    const int p = origin ? LSAPI_PERM_NET_ORIGIN : permission_index(permission.ptr, permission.len);
    if (!p || (p == LSAPI_PERM_NET_ORIGIN && !origin)) {   /* (one this Longshot does not have: never granted here) */
        lsapi_resolve_permissions_request(promise, false);
        return LSAPI_OK;
    }
    if (origin ? mod_has_origin(m, norm) : (int)(m->granted >> p & 1u)) {
        lsapi_resolve_permissions_request(promise, true);
        return LSAPI_OK;
    }
    if (origin && optional_k < 0) {   /* (a required origin it lacks: it would not run; asked for at the start) */
        lsapi_resolve_permissions_request(promise, false);
        return LSAPI_OK;
    }
    take();
    const Grants *g = grants_of(m->id);
    const int declined = g && (origin ? origins_has(&g->declined_origins, norm) : (int)(g->declined >> p & 1u));
    const int queued = declined ? 1 : queue_prompt(MKWVK_PROMPT_REQUEST, m->id, LSAPI_PERM_BIT(p), origin ? optional_k : -1, promise);
    give();
    if (declined) {
        lsapi_resolve_permissions_request(promise, false);
        return LSAPI_OK;
    }
    if (!queued) {
        modrt_message(ctx, "too many permission requests wait for the player (%d at most for a mod, %d for all of them)",
                      PROMPTS_PER_MOD, PROMPTS);
        return LSAPI_E_LIMIT;
    }
    hos_log_at(MODRT_LOG_INFO, "script runtime: %s asks the player for %s", m->id, origin ? norm : lsapi_permissions[p].name);
    return LSAPI_OK;
}

/* ---- the menu's thread: the prompt, the page's permissions, the switch's ---- */

void modrt_grants_hook(void (*save)(const char *id, const char *granted_json), void (*enable)(const char *id)) {
    save_hook = save, enable_hook = enable;
}

int modrt_prompt_on(const char *id) {
    const ModManifest *man = modrt_manifest(id);
    if (!man || !man->runtime) return 0;
    take();
    const Grants *g = grants_of(id);
    const lsapi_perm_bits missing = (declared(man, 0) & ~(g ? g->granted : 0)) | origins_missing(g, man);
    const int asked = missing && queue_prompt(MKWVK_PROMPT_ENABLE, id, missing, -1, 0);
    give();
    return asked;
}

int modrt_prompt_waiting(char *id, size_t cap, int *kind) {
    take();
    const Prompt *p = NULL;
    for (int i = 0; i < nprompts && !p; i++)
        if (!prompts[i].answered) p = &prompts[i];
    if (p) snprintf(id, cap, "%s", p->id), *kind = p->kind;
    give();
    return p != NULL;
}

uint32_t modrt_prompt_serial(void) {
    take();
    uint32_t serial = 0;
    for (int i = 0; i < nprompts && !serial; i++)
        if (!prompts[i].answered) serial = prompts[i].serial;
    give();
    return serial;
}

int modrt_prompt(MkwVkModPrompt *out) {
    static const char *names[32], *told[32];
    static char origin_names[32][ORIGIN_NAME];
    static int risks[32];
    static char id[136], version[24];
    take();
    const Prompt *p = NULL;
    for (int i = 0; i < nprompts && !p; i++)
        if (!prompts[i].answered) p = &prompts[i];
    Prompt copy;
    if (p) copy = *p;
    give();
    if (!p) return 0;
    const ModManifest *man = modrt_manifest(copy.id);
    memset(out, 0, sizeof *out);
    snprintf(id, sizeof id, "%s", copy.id);
    if (man) snprintf(version, sizeof version, "%u.%u.%u", man->version.major, man->version.minor, man->version.patch);
    else version[0] = 0;
    out->mod_id = id, out->mod_name = man && man->name ? man->name : id, out->version = version, out->kind = copy.kind;
    int n = 0;
    for (int b = 1; b < LSAPI_PERM_COUNT && n < 32; b++) {
        if (!(copy.ask >> b & 1u)) continue;
        if (b != LSAPI_PERM_NET_ORIGIN) {
            names[n] = lsapi_permissions[b].name, told[n] = lsapi_permissions[b].told;
            risks[n] = (int)lsapi_permissions[b].risk;
            n++;
            continue;
        }
        /* (each origin asked for by its name: the REQUEST's one, or the required ones not granted) */
        take();
        const Grants *g = grants_of(copy.id);
        if (man && copy.optional_k >= 0 && copy.optional_k < man->noptional_permissions) {
            const char *name = man->optional_permissions[copy.optional_k];
            if (n < 32 && origin_name(name, strlen(name), origin_names[n])) {
                names[n] = origin_names[n], told[n] = lsapi_permissions[b].told, risks[n] = (int)lsapi_permissions[b].risk;
                n++;
            }
        }
        for (int i = 0; man && copy.optional_k < 0 && i < man->npermissions && n < 32; i++)
            if (origin_wanted(g, man, i, origin_names[n])) {
                names[n] = origin_names[n], told[n] = lsapi_permissions[b].told, risks[n] = (int)lsapi_permissions[b].risk;
                n++;
            }
        give();
    }
    out->count = n, out->names = names, out->told = told, out->risks = risks, out->serial = copy.serial;
    return 1;
}

void modrt_prompt_answer(uint32_t serial, int allow) {
    char id[136] = "";
    char *json = NULL;
    int kind = -1, full = 0;
    take();
    Prompt *p = NULL;
    for (int i = 0; i < nprompts && !p; i++)
        if (!prompts[i].answered) p = &prompts[i];
    if (p && p->serial != serial) p = NULL;   /* (the prompt drawn went, with its mod, before the answer: not this one's) */
    if (p) snprintf(id, sizeof id, "%s", p->id);
    give();
    /* (the manifest, outside the lock: the origins a yes grants are those the prompt named) */
    const ModManifest *man = id[0] ? modrt_manifest(id) : NULL;
    take();
    for (int i = 0; i < nprompts && p; i++)   /* (still there, and still the one waiting) */
        if (!prompts[i].answered) {
            if (&prompts[i] != p || p->serial != serial) p = NULL;
            break;
        }
    if (p) {
        p->answered = 1, p->allow = allow != 0;
        kind = p->kind;
        Grants *g = grants_of(p->id);
        if (g && allow) g->granted |= p->ask & ~NET_BIT;
        if (g && allow && (p->ask & NET_BIT) && man) {
            char norm[ORIGIN_NAME];
            if (p->optional_k >= 0 && p->optional_k < man->noptional_permissions) {
                const char *name = man->optional_permissions[p->optional_k];
                if (origin_name(name, strlen(name), norm) && !origins_add(&g->origins, norm)) full = 1;
            }
            for (int i = 0; p->optional_k < 0 && i < man->npermissions; i++)
                if (origin_wanted(g, man, i, norm) && !origins_add(&g->origins, norm)) full = 1;
        }
        if (g && !allow && p->kind == MKWVK_PROMPT_REQUEST) {
            g->declined |= p->ask & ~NET_BIT;
            char norm[ORIGIN_NAME];
            if ((p->ask & NET_BIT) && man && p->optional_k >= 0 && p->optional_k < man->noptional_permissions &&
                origin_name(man->optional_permissions[p->optional_k], strlen(man->optional_permissions[p->optional_k]), norm))
                origins_add(&g->declined_origins, norm);
        }
        if (g && allow) json = granted_json(g);
        /* (an ENABLE allowed goes to the main thread too: a mod that waits for these, after Not now on its START prompt,
           starts now; modrt_perms_frame. Not now on one leaves nothing to do) */
        if (p->kind == MKWVK_PROMPT_ENABLE && !allow) memmove(p, p + 1, sizeof *p * (size_t)(nprompts-- - (p - prompts) - 1));
    }
    give();
    if (kind < 0) {
        free(json);
        return;
    }
    hos_log_at(MODRT_LOG_INFO, "mods: %s: the player %s the permissions it asked for", id, allow ? "granted" : "did not grant");
    if (full) hos_log_at(MODRT_LOG_WARN, "mods: %s: more than %d origins granted: the rest are not kept", id, ORIGINS);
    if (json && save_hook) save_hook(id, json);   /* (mods.json, at once) */
    free(json);
    if (allow && kind == MKWVK_PROMPT_ENABLE && enable_hook) enable_hook(id);
}

int modrt_permission(const char *id, int k, MkwVkModPermission *out) {
    const ModManifest *man = modrt_manifest(id);
    if (!man || k < 0 || k >= man->npermissions + man->noptional_permissions) return 0;
    const int optional = k >= man->npermissions;
    const char *name = optional ? man->optional_permissions[k - man->npermissions] : man->permissions[k];
    char norm[ORIGIN_NAME];
    const int origin = origin_name(name, strlen(name), norm);
    const int p = origin ? LSAPI_PERM_NET_ORIGIN : permission_index(name, strlen(name));
    memset(out, 0, sizeof *out);
    out->name = name, out->optional = optional;
    out->told = p ? lsapi_permissions[p].told : "";
    out->risk = p ? (int)lsapi_permissions[p].risk : (int)LSAPI_RISK_HIGH;
    take();
    const Grants *g = grants_of(id);
    out->granted = g && (origin ? origins_has(&g->origins, norm) : p && p != LSAPI_PERM_NET_ORIGIN && (g->granted >> p & 1u));
    give();
    return 1;
}

void modrt_permission_set(const char *id, int k, int on) {
    const ModManifest *man = modrt_manifest(id);
    if (!man || k < man->npermissions || k >= man->npermissions + man->noptional_permissions) return;   /* (optional only) */
    if (modrt_is_system(id)) return;   /* (longshot: a system mod holds what its manifest lists; no switch) */
    const char *name = man->optional_permissions[k - man->npermissions];
    char norm[ORIGIN_NAME];
    const int origin = origin_name(name, strlen(name), norm);
    const int p = origin ? LSAPI_PERM_NET_ORIGIN : permission_index(name, strlen(name));
    if (!p || (p == LSAPI_PERM_NET_ORIGIN && !origin)) return;
    char *json = NULL;
    int queued = 0, full = 0;
    take();
    Grants *g = grants_of(id);
    const int had = g && (origin ? origins_has(&g->origins, norm) : (int)(g->granted >> p & 1u));
    if (g && had != (on != 0)) {
        if (origin && on) {
            full = !origins_add(&g->origins, norm);
            origins_remove(&g->declined_origins, norm);
        } else if (origin) {
            origins_remove(&g->origins, norm);
        } else if (on) {
            g->granted |= LSAPI_PERM_BIT(p), g->declined &= ~(LSAPI_PERM_BIT(p));
        } else {
            g->granted &= ~(LSAPI_PERM_BIT(p));
        }
        if (!full) {
            json = granted_json(g);
            if (nswitches < SWITCHES) {
                Switch *s = &switches[nswitches++];
                snprintf(s->id, sizeof s->id, "%s", id);
                s->perm = p, s->on = on != 0;
                snprintf(s->origin, sizeof s->origin, "%s", origin ? norm : "");
                queued = 1;
            }
        }
    }
    give();
    if (full) hos_log_at(MODRT_LOG_WARN, "mods: %s: more than %d origins granted: %s is not kept", id, ORIGINS, norm);
    if (!json) return;
    hos_log_at(MODRT_LOG_INFO, "mods: %s: the player %s %s%s", id, on ? "granted" : "took back", name,
               queued ? "" : " (applied at the next start)");
    if (save_hook) save_hook(id, json);
    free(json);
}

/* ---- the main thread, at the acquire phase ---- */

static void note_changed(const char *id, const char *name, int on) {
    if (nchanged == (int)(sizeof changed_list / sizeof *changed_list)) return;
    snprintf(changed_list[nchanged].id, sizeof changed_list[nchanged].id, "%s", id);
    snprintf(changed_list[nchanged].name, sizeof changed_list[nchanged].name, "%s", name);
    changed_list[nchanged].on = on;
    nchanged++;
}

void modrt_perms_frame(void) {
    Prompt done[PROMPTS];
    Switch sw[SWITCHES];
    int ndone = 0, nsw = 0;
    take();
    for (int i = 0; i < nprompts;) {
        if (prompts[i].answered) {
            done[ndone++] = prompts[i];
            memmove(&prompts[i], &prompts[i + 1], sizeof *prompts * (size_t)(nprompts - i - 1));
            nprompts--;
        } else {
            i++;
        }
    }
    memcpy(sw, switches, sizeof *sw * (size_t)nswitches);
    nsw = nswitches, nswitches = 0;
    give();
    for (int i = 0; i < ndone; i++) {
        const Prompt *p = &done[i];
        if (p->kind == MKWVK_PROMPT_START || p->kind == MKWVK_PROMPT_UPDATE || p->kind == MKWVK_PROMPT_ENABLE) {
            if (p->allow) modrt_rows_granted(p->id, p->ask);
            continue;
        }
        ModRt *m = modrt_running_find(p->id);   /* (REQUEST: the mod that asked, when it still runs) */
        int given = m && p->allow;
        if (given && (p->ask & NET_BIT)) {   /* (an origin: the one the prompt named, kept by the answer) */
            const ModManifest *man = modrt_manifest(m->id);
            char norm[ORIGIN_NAME];
            given = man && p->optional_k >= 0 && p->optional_k < man->noptional_permissions &&
                    origin_name(man->optional_permissions[p->optional_k], strlen(man->optional_permissions[p->optional_k]),
                                norm) && modrt_perms_origin(m->id, norm);
            if (given && !mod_has_origin(m, norm)) {
                running_origin(m, norm, 1);
                note_changed(m->id, norm, 1);
            }
        } else if (given) {
            for (int b = 1; b < LSAPI_PERM_COUNT; b++)
                if ((p->ask >> b & 1u) && !(m->granted >> b & 1u))
                    m->granted |= LSAPI_PERM_BIT(b), note_changed(m->id, lsapi_permissions[b].name, 1), modui_permissions_changed();
        }
        for (int k = 0; k < p->npromises; k++) lsapi_resolve_permissions_request(p->promises[k], given);
    }
    for (int i = 0; i < nsw; i++) {
        ModRt *m = modrt_running_find(sw[i].id);
        if (!m) continue;
        if (sw[i].perm == LSAPI_PERM_NET_ORIGIN) {
            if (mod_has_origin(m, sw[i].origin) == sw[i].on) continue;
            running_origin(m, sw[i].origin, sw[i].on);
            note_changed(m->id, sw[i].origin, sw[i].on);
            continue;
        }
        if ((int)(m->granted >> sw[i].perm & 1u) == sw[i].on) continue;
        if (sw[i].on) m->granted |= LSAPI_PERM_BIT(sw[i].perm);
        else m->granted &= ~(LSAPI_PERM_BIT(sw[i].perm));
        if (!sw[i].on && sw[i].perm == LSAPI_PERM_INPUT_WRITE) modrt_equipment_gone(m);
        note_changed(m->id, lsapi_permissions[sw[i].perm].name, sw[i].on);
        modui_permissions_changed();   /* (a UI surface's taken back: its mounts are not drawn from the next snapshot) */
    }
}

void modrt_perms_fire(void) {
    const int n = nchanged;
    nchanged = 0;
    for (int i = 0; i < n; i++) {
        ModRt *m = modrt_running_find(changed_list[i].id);
        if (!m || m->stopped) continue;
        const char *name = changed_list[i].name;
        const lsapi_permission_changed e = {{name, strlen(name)}, changed_list[i].on != 0};
        lsapi_fire_permissions_changed(&m->api, &e);
    }
}

void modrt_perms_withdraw(const char *id) {
    take();
    for (int i = 0; i < nprompts;) {
        const Prompt *p = &prompts[i];
        if (!p->answered && p->kind != MKWVK_PROMPT_REQUEST && !strcmp(p->id, id)) {
            memmove(&prompts[i], &prompts[i + 1], sizeof *prompts * (size_t)(nprompts - i - 1));
            nprompts--;
        } else {
            i++;
        }
    }
    give();
}

void modrt_perms_gone(const ModRt *m) {
    take();
    for (int i = 0; i < nprompts;) {
        if (prompts[i].kind == MKWVK_PROMPT_REQUEST && !strcmp(prompts[i].id, m->id)) {
            memmove(&prompts[i], &prompts[i + 1], sizeof *prompts * (size_t)(nprompts - i - 1));
            nprompts--;
        } else {
            i++;
        }
    }
    give();
}
