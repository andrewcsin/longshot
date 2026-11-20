/* Native source mods, the game's half (Modding API spec 8.6; plan M11; docs/modding/native.md, the authors' guide). host/modapi/native_core.c opens the libraries and keeps what they
   registered; this file is what ties them to the game:

     the build's list: native_mods.txt in the game folder (nx2/native_mods.py), a line a native mod the build saw: its id,
       the hash of the code it built (host/mods.c's code hash: its native/ folder and its sites.toml), built or failed or left
       out, the library's path (relative to the game folder) and the note (the compiler's first error lines for a failure).
       host/mods.c reads it only when a manifest mod has a native/ folder (parity gate 5), and holds back whole a mod whose
       library is not built from its code as it is now, as a mod's own sites are held back (modrt_hold);
     the start: each native mod the resolver loads (host/mods.c, after modrt_resolve, before any script starts) opened and
       its entry called on this thread with the table; the frame phases added once one has started (orders 101 and 111:
       right after the script runtime's frame and update, so a native mod's frame and update come where a script's do);
       the shutdown callbacks at the process's exit;
     the hook sites: a named site of the game's table tapped (host/game/sites.c hos_site_tap: told before its own
       callback, read-only, on any thread), or one of the mod's own sites (host/modapi/hooks.c gives its slot to the native
       listener: written back and answered only at a serial site reached on the main thread);
     the settings (host/modapi/settings.c), and longshot/native's call for the scripts (host/modapi/services.c's thunk calls
       native_call here once one loads).

   Nothing here runs without a native mod: no list read, no library, no phase, no tap. */
#include "modrt_internal.h"
#include "modrt.h"
#include "native_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/phases.h"
#include "game/sites.h"

#define NATIVE_ROWS 64
#define NATIVE_LIST_MAX (1u << 20)
#define NATIVE_TAPS 8            /* native listeners of one named site */
#define NATIVE_SITES 512         /* named sites the host may have (host/game/sites.def) */

/* ---- the build's list ---- */

typedef struct {
    char id[136];
    char hash[32];
    char state[16];              /* "built", "failed", "left" */
    char lib[512];               /* relative to the game folder, '/' between */
    char note[1024];
} Row;
static Row rows[NATIVE_ROWS];
static int nrows, list_read;
static char game_root[1024];

int modrt_native_read(const char *game_dir) {
    if (list_read) return nrows;
    list_read = 1;
    snprintf(game_root, sizeof game_root, "%s", game_dir ? game_dir : "");
    char path[1100];
    snprintf(path, sizeof path, "%snative_mods.txt", game_root);
    for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *text = (char *)malloc(NATIVE_LIST_MAX + 1);
    const size_t len = text ? fread(text, 1, NATIVE_LIST_MAX + 1, f) : 0;
    fclose(f);
    if (!text || len > NATIVE_LIST_MAX || strncmp(text, "# native_mods.txt 1:", 20)) {
        free(text);
        hos_log_at(MODRT_LOG_WARN, "mods: %s is not a list this Longshot reads: no native mod loads", path);
        return 0;
    }
    text[len] = 0;
    int bad = 0;
    for (char *line = strchr(text, '\n'); line && *++line;) {
        char *next = strchr(line, '\n');
        if (next) *next = 0;
        if (*line && *line != '#') {
            char *f5[5];
            int n = 0;
            for (char *p = line; n < 5; n++) {
                f5[n] = p;
                char *t = n < 4 ? strchr(p, '\t') : NULL;
                if (!t) {
                    n++;
                    break;
                }
                *t = 0;
                p = t + 1;
            }
            Row *r = &rows[nrows];
            if (n == 5 && nrows < NATIVE_ROWS && f5[0][0] && strlen(f5[0]) < sizeof r->id && strlen(f5[1]) < sizeof r->hash &&
                strlen(f5[2]) < sizeof r->state && strlen(f5[3]) < sizeof r->lib && !strstr(f5[3], "..") &&
                f5[3][0] != '/' && !strchr(f5[3], ':')) {
                snprintf(r->id, sizeof r->id, "%s", f5[0]);
                snprintf(r->hash, sizeof r->hash, "%s", f5[1]);
                snprintf(r->state, sizeof r->state, "%s", f5[2]);
                snprintf(r->lib, sizeof r->lib, "%s", f5[3]);
                snprintf(r->note, sizeof r->note, "%s", f5[4]);
                for (char *p = r->note; *p; p++) if (*p == '\r') *p = 0;
                nrows++;
            } else {
                bad++;
            }
        }
        if (!next) break;
        line = next;
    }
    free(text);
    if (bad) hos_log_at(MODRT_LOG_WARN, "mods: %s: %d line(s) left out (not the build's format)", path, bad);
    return nrows;
}

static const Row *row_of(const char *id) {
    for (int i = 0; i < nrows; i++)
        if (!strcmp(rows[i].id, id)) return &rows[i];
    return NULL;
}

int modrt_native_built(const char *id, const char *hash, char *why, size_t cap) {
    const Row *r = row_of(id);
    if (!r || strcmp(r->hash, hash)) {
        snprintf(why, cap, "waits for a build: the game is not built with %s native code yet (Rebuild for mods, in Longshot "
                 "Builder)", r ? "its new" : "its");
        return 0;
    }
    if (!strcmp(r->state, "failed")) {
        snprintf(why, cap, "its native code did not compile: %s", r->note[0] ? r->note : "see the build's log");
        return 0;
    }
    if (strcmp(r->state, "built")) {
        snprintf(why, cap, "waits for a build: the last build left its native code out (%s)", r->note[0] ? r->note : "not taken");
        return 0;
    }
    if (cap) why[0] = 0;
    return 1;
}

/* ---- the table's game members ---- */

struct LsnSite {
    const char *name;
    Ctx *c;                      /* NULL: no context (never at a real site) */
    HosModsiteVisit *v;          /* an own site's visit, NULL for a named site */
    int writable, answers, answer, wrote;
};

typedef struct {
    LsnMod *mod;
    LsnSiteFn fn;
    void *user;
} Tap;
static Tap taps[NATIVE_SITES][NATIVE_TAPS];
static int ntaps[NATIVE_SITES];
static const char *tap_names[NATIVE_SITES];

typedef struct {
    LsnMod *mod;
    LsnSiteFn fn;
    void *user;
    int worker, answers, nargs;
    char name[64];
} Own;
static Own own[HOS_MODSITES];

static void tap_visit(int site, Ctx *A64_NOESC c) {
    if (site < 0 || site >= NATIVE_SITES) return;
    const int n = __atomic_load_n(&ntaps[site], __ATOMIC_ACQUIRE);
    for (int k = 0; k < n; k++) {
        Tap *t = &taps[site][k];
        if (!lsn_core_enabled(t->mod)) continue;
        LsnSite s = {tap_names[site], c, NULL, 0, 0, 0, 0};
        const int64_t t0 = hos_now_ns();
        t->fn(t->user, &s);
        lsn_core_timed(t->mod, hos_now_ns() - t0, tap_names[site]);
    }
}

static int own_visit(HosModsiteVisit *v, int *write_back) {
    Own *o = v->slot < HOS_MODSITES ? &own[v->slot] : NULL;
    if (!o || !o->mod || !lsn_core_enabled(o->mod)) return 0;
    /* (the rule of docs/dev/reference/hooks.md#who-may-change-the-outcome: only a serial site reached on the game's main
       thread changes anything; elsewhere the native code reads, as a script's worker listener would) */
    LsnSite s = {o->name, (Ctx *)hos_modsite_context(), v, !o->worker && game_phase_on_thread(GAME_PHASE_ACQUIRE), o->answers,
                 0, 0};
    const int64_t t0 = hos_now_ns();
    o->fn(o->user, &s);
    lsn_core_timed(o->mod, hos_now_ns() - t0, o->name);
    if (s.wrote) *write_back = 1;
    return s.answer;
}

static LsnStatus api_listen_site(LsnMod *self, const char *name, LsnSiteFn fn, void *user) {
    if (!self || !name || !fn) return LSN_E_ARGUMENT;
    if (!lsn_core_registering(self)) return LSN_E_STATE;
    const int i = hos_site_index(name);
    if (i < 0 || i >= NATIVE_SITES) {
        hos_log_at(MODRT_LOG_WARN, "mod runtime: %s: native: no site \"%.64s\" in this game's site table", lsn_core_id(self),
                   name);
        return LSN_E_UNKNOWN;
    }
    if (ntaps[i] >= NATIVE_TAPS) return LSN_E_LIMIT;
    tap_names[i] = hos_site_name(i);
    taps[i][ntaps[i]] = (Tap){self, fn, user};
    __atomic_store_n(&ntaps[i], ntaps[i] + 1, __ATOMIC_RELEASE);
    hos_site_tap_handler(tap_visit);
    hos_site_tap(i);
    return LSN_OK;
}

static LsnStatus api_listen_own_site(LsnMod *self, const char *name, LsnSiteFn fn, void *user) {
    if (!self || !name || !fn || strlen(name) >= sizeof own[0].name) return LSN_E_ARGUMENT;
    if (!lsn_core_registering(self)) return LSN_E_STATE;
    int slot, worker, answers, nargs;
    char why[240];
    if (!modrt_sites_take_native(lsn_core_id(self), name, &slot, &worker, &answers, &nargs, why, sizeof why)) {
        hos_log_at(MODRT_LOG_WARN, "mod runtime: %s: native: its site \"%s\" cannot be listened to: %s", lsn_core_id(self), name,
                   why);
        return strstr(why, "already") ? LSN_E_TAKEN : LSN_E_UNKNOWN;
    }
    Own *o = &own[slot];
    o->fn = fn, o->user = user, o->worker = worker, o->answers = answers, o->nargs = nargs;
    snprintf(o->name, sizeof o->name, "%s", name);
    __atomic_store_n(&o->mod, self, __ATOMIC_RELEASE);
    __atomic_store_n(&modrt_native_visit, own_visit, __ATOMIC_RELEASE);
    return LSN_OK;
}

static const char *api_site_name(const LsnSite *s) { return s && s->name ? s->name : ""; }

static uint64_t api_site_reg(const LsnSite *s, int reg) {
    if (!s || !s->c || reg < 0 || reg >= 64) return 0;
    return reg < 32 ? s->c->x[reg] : s->c->vreg[reg - 32][0];
}

static int api_site_nargs(const LsnSite *s) { return s && s->v ? s->v->nargs : 0; }

static uint64_t api_site_arg(const LsnSite *s, int i) {
    return s && s->v && i >= 0 && i < s->v->nargs ? s->v->v[i] : 0;
}

static int api_site_writable(const LsnSite *s) { return s && s->writable; }

static LsnStatus api_site_set_arg(LsnSite *s, int i, uint64_t bits) {
    if (!s || !s->v || i < 0 || i >= s->v->nargs) return LSN_E_ARGUMENT;
    if (!s->writable) return LSN_E_STATE;
    s->v->v[i] = bits;
    s->wrote = 1;
    return LSN_OK;
}

static LsnStatus api_site_answer(LsnSite *s, int answer) {
    if (!s) return LSN_E_ARGUMENT;
    if (!s->writable || !s->answers) return LSN_E_STATE;
    s->answer = answer != 0;
    return LSN_OK;
}

static LsnStatus api_setting_json(LsnMod *self, const char *id, char *out, size_t cap, size_t *need) {
    if (!self || !id) return LSN_E_ARGUMENT;
    char *json = NULL;
    const int r = modrt_setting_value(lsn_core_id(self), id, &json);
    if (r <= 0) return r ? LSN_E_LIMIT : LSN_E_UNKNOWN;
    const size_t n = strlen(json);
    if (need) *need = n + 1;
    if (!out || cap < n + 1) {
        free(json);
        return LSN_E_LIMIT;
    }
    memcpy(out, json, n + 1);
    free(json);
    return LSN_OK;
}

static LsnApi table;

/* ---- longshot/native: the scripts' calls ---- */

static lsapi_status native_call(lsapi_ctx *ctx, lsapi_str name, lsapi_json args, lsapi_json *out) {
    static char *held;   /* (valid until the next call: the adapter copies it into the script's at once) */
    ModRt *m = ctx->mod;
    char target[136], fn[LSN_CORE_NAME];
    const char *colon = NULL;
    for (size_t i = name.len; i > 0 && !colon; i--)
        if (name.ptr[i - 1] == ':') colon = name.ptr + i - 1;
    const size_t tl = colon ? (size_t)(colon - name.ptr) : strlen(m->id), fl = colon ? name.len - tl - 1 : name.len;
    if (tl == 0 || tl >= sizeof target || fl == 0 || fl >= sizeof fn) {
        modrt_message(ctx, "\"%.*s\" is not a native function's name (\"add\", or \"<owner>/<name>:add\")",
                      (int)(name.len > 80 ? 80 : name.len), name.ptr);
        return LSAPI_E_ARGUMENT;
    }
    memcpy(target, colon ? name.ptr : m->id, tl), target[tl] = 0;
    memcpy(fn, colon ? colon + 1 : name.ptr, fl), fn[fl] = 0;
    if (memchr(target, 0, tl) || memchr(fn, 0, fl)) {
        modrt_message(ctx, "a native function's name holds no NUL");
        return LSAPI_E_ARGUMENT;
    }
    if (strcmp(target, m->id)) {   /* (a dependency's: named in this mod's dependencies, never one it is incompatible with) */
        int dep = 0;
        for (int i = 0; m->man && i < m->man->ndeps && !dep; i++)
            dep = m->man->deps[i].kind != MOD_DEP_INCOMPATIBLE && !strcmp(m->man->deps[i].id, target);
        if (!dep) {
            modrt_error_fields(ctx, target, "refused");
            modrt_message(ctx, "%s is not in this mod's dependencies", target);
            return LSAPI_E_MOD_CALL;
        }
    }
    char why[320], *result = NULL;
    size_t len = 0;
    const LsnMod *nm = lsn_core_find(target);
    const LsnStatus st = lsn_core_call(target, fn, args.ptr, args.len, &result, &len, why, sizeof why);
    if (st == LSN_OK) {
        free(held);
        held = result;
        *out = (lsapi_json){result, len};
        return LSAPI_OK;
    }
    modrt_message(ctx, "%s", why);
    if (st == LSN_E_LIMIT) return LSAPI_E_LIMIT;
    modrt_error_fields(ctx, target, !nm || !lsn_core_enabled(nm) ? "not-running" : st == LSN_E_UNKNOWN ? "no-export"
                                    : st == LSN_E_ARGUMENT || strstr(why, "not a value") ? "value" : "threw");
    return LSAPI_E_MOD_CALL;
}

/* ---- the start, the frames, the end ---- */

static int64_t last_frame_ns;

static void on_frame(void *user, uint64_t frame) {
    (void)user;
    if (!game_phase_on_thread(GAME_PHASE_ACQUIRE)) return;
    const int64_t now = hos_now_ns();
    const double dt = last_frame_ns ? (double)(now - last_frame_ns) / 1e9 : 0.0;
    last_frame_ns = now;
    lsn_core_tick(LSN_POINT_FRAME, (int64_t)(frame & (uint64_t)LSAPI_INT_MAX), dt);
}

static void on_update(void *user, uint64_t frame) {
    (void)user;
    if (!game_phase_on_thread(GAME_PHASE_ACQUIRE)) return;
    lsn_core_tick(LSN_POINT_UPDATE, (int64_t)(frame & (uint64_t)LSAPI_INT_MAX), 0.0);
}

static void at_exit(void) { lsn_core_shutdown(); }

int modrt_native_load(const char *id, const char *dir) {
    const Row *r = row_of(id);
    if (!r || strcmp(r->state, "built")) return 0;
    if (!table.version) {
        lsn_core_api_base(&table);
        table.listen_site = api_listen_site;
        table.listen_own_site = api_listen_own_site;
        table.site_name = api_site_name;
        table.site_reg = api_site_reg;
        table.site_nargs = api_site_nargs;
        table.site_arg = api_site_arg;
        table.site_writable = api_site_writable;
        table.site_set_arg = api_site_set_arg;
        table.site_answer = api_site_answer;
        table.setting_json = api_setting_json;
    }
    char lib[1600], why[400];
    snprintf(lib, sizeof lib, "%s%s", game_root, r->lib);
    for (char *p = lib; *p; p++) if (*p == '\\') *p = '/';
    const int64_t t0 = hos_now_ns();
    LsnMod *m = lsn_core_open(id, dir, lib, why, sizeof why);
    if (!m || !lsn_core_start(m, &table, why, sizeof why)) {
        hos_log_at(MODRT_LOG_WARN, "mods: %s: its native code is not started: %s", id, why);
        modrt_refuse(id, why);
        return 0;
    }
    modrt_native_call = native_call;
    hos_log_at(MODRT_LOG_INFO, "mods: %s: its native code started (%s, %.1f ms)", id, r->lib, (double)(hos_now_ns() - t0) / 1e6);
    return 1;
}

void modrt_native_begin(void) {
    static int begun;
    int any = 0;
    for (int i = 0; i < lsn_core_count(); i++) any |= lsn_core_started(lsn_core_at(i));
    if (!any || begun++) return;
    /* (orders 101 and 111: right after the script runtime's frame and update, host/game/phases.h) */
    if (!game_phase_add(GAME_PHASE_ACQUIRE, 101, on_frame, NULL) || !game_phase_add(GAME_PHASE_ACQUIRE, 111, on_update, NULL))
        hos_log_at(MODRT_LOG_ERROR, "mods: the acquire phase's table is full: native mods get no frames");
    atexit(at_exit);
}

void modrt_native_set_enabled(const char *id, int on) { lsn_core_set_enabled(lsn_core_find(id), on); }

int modrt_native_running(const char *id) { return lsn_core_enabled(lsn_core_find(id)); }
