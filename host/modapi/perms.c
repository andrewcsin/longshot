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

   The prompt is drawn by the Insert menu (gpu/vk/vk_menu.cpp), above anything a mod can draw, and answered only by the
   player's own keys, mouse or controller (MkwVkHost.mod_prompt, mod_prompt_answer; version 39). The menu's thread answers
   and writes mods.json; the game's main thread applies an answer to the running mods at the next acquire phase
   (modrt_perms_frame: before the frame event, so a request's continuation already holds what it was given), and
   permissions.changed fires after update and settings.changed (modrt_perms_fire). Everything shared between the two threads
   is under one short spin lock. */
#include "modrt_internal.h"
#include "modrt.h"
#include "mod_json.h"
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODS 256          /* mods whose grants are kept (every manifest mod of the list) */
#define PROMPTS 32        /* prompts waiting at once, all mods together */
#define PROMPTS_PER_MOD 4 /* prompts one mod may have waiting (each merges what it asks again) */
#define PROMPT_PROMISES 8 /* requests of one permission by one mod answered by one prompt */
#define SWITCHES 64       /* the Mods tab's switches waiting for the next frame */

typedef struct {
    char id[136];
    uint32_t granted;     /* bits of lsapi_permission */
    uint32_t declined;    /* asked for at run time in this session and turned down: not asked again */
    char unknown[512];    /* the names of its "granted" list this Longshot does not know, as JSON strings with a ',' before
                             each: kept in mods.json as they are (a newer launcher's) */
} Grants;

typedef struct {
    int kind;             /* MKWVK_PROMPT_* */
    uint32_t serial;      /* its own number, never 0: the menu's answer names it */
    char id[136];
    uint32_t ask;         /* the permissions asked for */
    lsapi_promise promises[PROMPT_PROMISES];
    int npromises;
    int answered, allow;  /* the menu's answer, for the main thread */
} Prompt;

typedef struct {
    char id[136];
    int perm;             /* lsapi_permission */
    int on;
} Switch;

typedef struct {
    char id[136];
    int perm, on;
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

/* (under the lock) the mod's "granted" list as mods.json keeps it: every permission it holds, then the names kept as they
   were */
static void granted_json(const Grants *g, char *out, size_t cap) {
    size_t k = (size_t)snprintf(out, cap, "[");
    for (int p = 1; p < LSAPI_PERM_COUNT && k < cap; p++)
        if (g->granted >> p & 1u) k += (size_t)snprintf(out + k, cap - k, "%s\"%s\"", k > 1 ? "," : "", lsapi_permissions[p].name);
    if (k < cap && g->unknown[0]) k += (size_t)snprintf(out + k, cap - k, "%s", k > 1 ? g->unknown : g->unknown + 1);
    if (k < cap) snprintf(out + k, cap - k, "]");
}

/* Bits of a manifest's permissions (optional: its optionalPermissions) this Longshot has */
static uint32_t declared(const ModManifest *man, int optional) {
    uint32_t bits = 0;
    char *const *list = optional ? man->optional_permissions : man->permissions;
    const int n = optional ? man->noptional_permissions : man->npermissions;
    for (int i = 0; i < n; i++) {
        const int p = permission_index(list[i], strlen(list[i]));
        if (p) bits |= 1u << p;
    }
    return bits;
}

/* ---- what the loader tells ---- */

void modrt_perms_listed(const char *id, const char *json) {
    take();
    Grants *g = grants_of(id);
    give();
    if (!g || !json) return;
    char why[64];
    ModJson *v = mod_json_parse(json, strlen(json), why, sizeof why);
    uint32_t bits = 0;
    char unknown[sizeof g->unknown] = "";
    size_t k = 0;
    for (const ModJson *e = v && v->type == MOD_JSON_ARRAY ? v->child : NULL; e; e = e->next) {
        if (e->type != MOD_JSON_STRING) continue;
        const int p = permission_index(e->str, strlen(e->str));
        if (p) {
            bits |= 1u << p;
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
    snprintf(g->unknown, sizeof g->unknown, "%s", unknown);
    give();
}

/* (under the lock) a prompt queued, or merged into one that waits for the same mod and kind: 1, 0 when the queue is full
   (PROMPTS in all, PROMPTS_PER_MOD for the mod) or the prompt it merges into holds PROMPT_PROMISES requests already */
static int queue_prompt(int kind, const char *id, uint32_t ask, lsapi_promise promise) {
    int mine = 0;
    for (int i = 0; i < nprompts; i++) {
        Prompt *p = &prompts[i];
        if (!p->answered && !strcmp(p->id, id)) mine++;
        if (p->answered || p->kind != kind || strcmp(p->id, id) || (kind == MKWVK_PROMPT_REQUEST && p->ask != ask)) continue;
        if (promise && p->npromises == PROMPT_PROMISES) return 0;
        p->ask |= ask;
        if (promise) p->promises[p->npromises++] = promise;
        return 1;
    }
    if (nprompts == PROMPTS || mine >= PROMPTS_PER_MOD) return 0;
    Prompt *p = &prompts[nprompts++];
    memset(p, 0, sizeof *p);
    p->kind = kind, p->ask = ask;
    if (!++prompt_serial) prompt_serial = 1;
    p->serial = prompt_serial;
    snprintf(p->id, sizeof p->id, "%s", id);
    if (promise) p->promises[p->npromises++] = promise;
    return 1;
}

void modrt_prompt_start(const char *id, uint32_t missing, int update) {
    take();
    const int queued = queue_prompt(update ? MKWVK_PROMPT_UPDATE : MKWVK_PROMPT_START, id, missing, 0);
    give();
    if (queued) hos_log_at(MODRT_LOG_INFO, "mods: %s: the game asks the player for the permissions it waits for", id);
    else hos_log_at(MODRT_LOG_WARN, "mods: %s: too many permission prompts wait: the game does not ask now (turn the mod off "
                    "and on in the Mods tab to be asked)", id);
}

uint32_t modrt_perms_granted(const char *id) {
    take();
    const Grants *g = NULL;
    for (int i = 0; i < ngrants && !g; i++)
        if (!strcmp(grants[i].id, id)) g = &grants[i];
    const uint32_t bits = g ? g->granted : 0;
    give();
    return bits;
}

/* ---- the API ---- */

lsapi_status lsapi_impl_permissions_has(lsapi_ctx *ctx, lsapi_str permission, bool *out) {
    const int p = permission_index(permission.ptr, permission.len);
    *out = p && (ctx->mod->granted >> p & 1u);
    return LSAPI_OK;
}

lsapi_status lsapi_impl_permissions_request(lsapi_ctx *ctx, lsapi_str permission, lsapi_promise promise) {
    ModRt *m = ctx->mod;
    const ModManifest *man = modrt_manifest(m->id);
    int in_manifest = 0;
    for (int i = 0; man && i < man->noptional_permissions && !in_manifest; i++)
        in_manifest = strlen(man->optional_permissions[i]) == permission.len &&
                      !memcmp(man->optional_permissions[i], permission.ptr, permission.len);
    for (int i = 0; man && i < man->npermissions && !in_manifest; i++)
        in_manifest = strlen(man->permissions[i]) == permission.len && !memcmp(man->permissions[i], permission.ptr, permission.len);
    if (!in_manifest) {
        modrt_message(ctx, "\"%.*s\" is not one of mod.json's optionalPermissions: a mod asks only for what its manifest "
                      "names", (int)(permission.len > 64 ? 64 : permission.len), permission.ptr);
        return LSAPI_E_ARGUMENT;
    }
    const int p = permission_index(permission.ptr, permission.len);
    if (!p) {   /* (one this Longshot does not have: never granted here) */
        lsapi_resolve_permissions_request(promise, false);
        return LSAPI_OK;
    }
    if (m->granted >> p & 1u) {
        lsapi_resolve_permissions_request(promise, true);
        return LSAPI_OK;
    }
    take();
    const Grants *g = grants_of(m->id);
    const int declined = g && (g->declined >> p & 1u);
    const int queued = declined ? 1 : queue_prompt(MKWVK_PROMPT_REQUEST, m->id, 1u << p, promise);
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
    hos_log_at(MODRT_LOG_INFO, "script runtime: %s asks the player for %s", m->id, lsapi_permissions[p].name);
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
    const uint32_t missing = declared(man, 0) & ~(g ? g->granted : 0);
    const int asked = missing && queue_prompt(MKWVK_PROMPT_ENABLE, id, missing, 0);
    give();
    return asked;
}

int modrt_prompt(MkwVkModPrompt *out) {
    static const char *names[32], *told[32];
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
    for (int b = 1; b < LSAPI_PERM_COUNT && n < 32; b++)
        if (copy.ask >> b & 1u) {
            names[n] = lsapi_permissions[b].name, told[n] = lsapi_permissions[b].told;
            risks[n] = (int)lsapi_permissions[b].risk;
            n++;
        }
    out->count = n, out->names = names, out->told = told, out->risks = risks, out->serial = copy.serial;
    return 1;
}

void modrt_prompt_answer(uint32_t serial, int allow) {
    char id[136] = "", json[1200] = "";
    int kind = -1;
    take();
    Prompt *p = NULL;
    for (int i = 0; i < nprompts && !p; i++)
        if (!prompts[i].answered) p = &prompts[i];
    if (p && p->serial != serial) p = NULL;   /* (the prompt drawn went, with its mod, before the answer: not this one's) */
    if (p) {
        p->answered = 1, p->allow = allow != 0;
        kind = p->kind;
        snprintf(id, sizeof id, "%s", p->id);
        Grants *g = grants_of(p->id);
        if (g && allow) g->granted |= p->ask;
        if (g && !allow && p->kind == MKWVK_PROMPT_REQUEST) g->declined |= p->ask;
        if (g && allow) granted_json(g, json, sizeof json);
        /* (an ENABLE allowed goes to the main thread too: a mod that waits for these, after Not now on its START prompt,
           starts now; modrt_perms_frame. Not now on one leaves nothing to do) */
        if (p->kind == MKWVK_PROMPT_ENABLE && !allow) memmove(p, p + 1, sizeof *p * (size_t)(nprompts-- - (p - prompts) - 1));
    }
    give();
    if (kind < 0) return;
    hos_log_at(MODRT_LOG_INFO, "mods: %s: the player %s the permissions it asked for", id, allow ? "granted" : "did not grant");
    if (json[0] && save_hook) save_hook(id, json);   /* (mods.json, at once) */
    if (allow && kind == MKWVK_PROMPT_ENABLE && enable_hook) enable_hook(id);
}

int modrt_permission(const char *id, int k, MkwVkModPermission *out) {
    const ModManifest *man = modrt_manifest(id);
    if (!man || k < 0 || k >= man->npermissions + man->noptional_permissions) return 0;
    const int optional = k >= man->npermissions;
    const char *name = optional ? man->optional_permissions[k - man->npermissions] : man->permissions[k];
    const int p = permission_index(name, strlen(name));
    memset(out, 0, sizeof *out);
    out->name = name, out->optional = optional;
    out->told = p ? lsapi_permissions[p].told : "";
    out->risk = p ? (int)lsapi_permissions[p].risk : (int)LSAPI_RISK_HIGH;
    take();
    const Grants *g = grants_of(id);
    out->granted = p && g && (g->granted >> p & 1u);
    give();
    return 1;
}

void modrt_permission_set(const char *id, int k, int on) {
    const ModManifest *man = modrt_manifest(id);
    if (!man || k < man->npermissions || k >= man->npermissions + man->noptional_permissions) return;   /* (optional only) */
    const char *name = man->optional_permissions[k - man->npermissions];
    const int p = permission_index(name, strlen(name));
    if (!p) return;
    char json[1200] = "";
    take();
    Grants *g = grants_of(id);
    int queued = 0;
    if (g && (int)(g->granted >> p & 1u) != (on != 0)) {
        if (on) g->granted |= 1u << p, g->declined &= ~(1u << p);
        else g->granted &= ~(1u << p);
        granted_json(g, json, sizeof json);
        if (nswitches < SWITCHES) {
            snprintf(switches[nswitches].id, sizeof switches[nswitches].id, "%s", id);
            switches[nswitches].perm = p, switches[nswitches].on = on != 0;
            nswitches++, queued = 1;
        }
    }
    give();
    if (!json[0]) return;
    hos_log_at(MODRT_LOG_INFO, "mods: %s: the player %s %s%s", id, on ? "granted" : "took back", name,
               queued ? "" : " (applied at the next start)");
    if (save_hook) save_hook(id, json);
}

/* ---- the main thread, at the acquire phase ---- */

static void note_changed(const char *id, int perm, int on) {
    if (nchanged == (int)(sizeof changed_list / sizeof *changed_list)) return;
    snprintf(changed_list[nchanged].id, sizeof changed_list[nchanged].id, "%s", id);
    changed_list[nchanged].perm = perm, changed_list[nchanged].on = on;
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
        if (m && p->allow)
            for (int b = 1; b < LSAPI_PERM_COUNT; b++)
                if ((p->ask >> b & 1u) && !(m->granted >> b & 1u))
                    m->granted |= 1u << b, note_changed(m->id, b, 1), modui_permissions_changed();
        for (int k = 0; k < p->npromises; k++) lsapi_resolve_permissions_request(p->promises[k], m && p->allow);
    }
    for (int i = 0; i < nsw; i++) {
        ModRt *m = modrt_running_find(sw[i].id);
        if (!m || (int)(m->granted >> sw[i].perm & 1u) == sw[i].on) continue;
        if (sw[i].on) m->granted |= 1u << sw[i].perm;
        else m->granted &= ~(1u << sw[i].perm);
        note_changed(m->id, sw[i].perm, sw[i].on);
        modui_permissions_changed();   /* (a UI surface's taken back: its mounts are not drawn from the next snapshot) */
    }
}

void modrt_perms_fire(void) {
    const int n = nchanged;
    nchanged = 0;
    for (int i = 0; i < n; i++) {
        ModRt *m = modrt_running_find(changed_list[i].id);
        if (!m || m->stopped) continue;
        const char *name = lsapi_permissions[changed_list[i].perm].name;
        const lsapi_permission_changed e = {{name, strlen(name)}, changed_list[i].on != 0};
        lsapi_fire_permissions_changed(&m->api, &e);
    }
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
