/* longshot/gfx (Modding API spec 10.3): a mod's screen effects, the host's half. The renderer's half is
   gpu/vk/vk_effects.cpp, which takes the list through MkwVkHost (version 37: fx_generation, fx_list, fx_code, fx_note) and
   draws each effect as a full-screen pass at its point; assets/modding/docs/gfx.md is the guide, and
   docs/dev/reference/architecture.md#screen-effects the rules.

     gfx.effect(options)   checks the options, reads the mod's shader (a .glsl file and the .glsl.spv longshot-mod shaders
                           compiled beside it), checks the SPIR-V against the template (gpu/vk/fx_spirv.h) and that it was
                           compiled from that .glsl as it is now (glslang's -g keeps the source), sets its params by name,
                           and lists it for the renderer. Every refusal is an ArgumentError saying why.
     Effect.set(params)    changes params by name (the others keep theirs); setEnabled(on) switches it; info() is what the
                           renderer last said of it (fx_note); release() takes it off the list.

   The table is read by the renderer's thread (fx_list, fx_code, fx_note) while the game's main thread changes it, under a
   short spin lock of its own; nothing else of the runtime is touched there. With no effect ever made, fx_generation is one
   relaxed load that answers 0 and the renderer does nothing (gate 5). */
#include "modrt_internal.h"
#include "mod_json.h"
#include "../../gpu/vk/fx_spirv.h"
#include "../../gpu/vk/mod_gfx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GLSL_MAX ((size_t)1 << 20)   /* bytes of a shader's GLSL */
#define WHY_MAX 200

typedef struct {
    uint32_t id;                  /* never 0, never used again; the handle's id and generation both */
    ModRt *m;
    char mod[MKWVK_FX_MOD];
    int point, on;
    uint64_t made;                /* the order it was made in */
    uint32_t *code;
    size_t nwords;
    FxShaderInfo info;
    uint8_t params[MKWVK_FX_PARAM_BYTES];
    uint32_t revision;
    int state;                    /* MKWVK_FX_*: the renderer's last word (fx_note) */
    uint32_t gpu_us;
    char why[WHY_MAX];
} Fx;

static Fx *fxs[MKWVK_FX_MAX];     /* in the order the renderer runs them (sort_effects) */
static int nfx;
static uint32_t next_id;
static uint64_t next_made;
static uint64_t generation;       /* (__atomic) 0 until the first effect */
static char spin;                 /* (__atomic) the table's lock: the main thread and the renderer's */

static void lock(void) {
    while (__atomic_test_and_set(&spin, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&spin, __ATOMIC_RELAXED)) {
        }
}
static void unlock(void) { __atomic_clear(&spin, __ATOMIC_RELEASE); }

/* The mod's place in the load order (its index among the running mods), for the renderer's order */
static int load_place(const ModRt *m) {
    for (int i = 0; i < modrt_nrunning; i++)
        if (modrt_running[i] == m) return i;
    return modrt_nrunning;
}

/* (lock held) by point, then load order, then the order made; and the generation moved on */
static void changed(void) {
    for (int i = 1; i < nfx; i++)
        for (int k = i; k > 0; k--) {
            Fx *a = fxs[k - 1], *b = fxs[k];
            const int pa = load_place(a->m), pb = load_place(b->m);
            const int later = a->point != b->point ? a->point > b->point : pa != pb ? pa > pb : a->made > b->made;
            if (!later) break;
            fxs[k - 1] = b, fxs[k] = a;
        }
    __atomic_add_fetch(&generation, 1, __ATOMIC_RELEASE);
}

static Fx *live(ModRt *m, lsapi_handle h) {
    for (int i = 0; i < nfx; i++)
        if (fxs[i]->id == h.id && h.generation == h.id && fxs[i]->m == m) return fxs[i];
    return NULL;
}

static void fx_free(Fx *f) {
    if (!f) return;
    free(f->code);
    free(f);
}

/* A relative path inside the mod ('/'-separated, no '.', '..', backslash, ':' or control) */
static int path_ok(const char *s) {
    if (!*s || *s == '/' || strlen(s) > 1024) return 0;
    const char *part = s;
    for (const char *p = s;; p++) {
        if (*p == '/' || !*p) {
            const size_t n = (size_t)(p - part);
            if (!n || n > 255 || (n == 1 && part[0] == '.') || (n == 2 && part[0] == '.' && part[1] == '.')) return 0;
            if (!*p) return 1;
            part = p + 1;
        } else if (*p == '\\' || *p == ':' || (unsigned char)*p < 0x20 || *p == 0x7F) {
            return 0;
        }
    }
}

/* Text with every CR LF as LF, in place: its new length */
static size_t lf_only(char *s, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (!(s[i] == '\r' && i + 1 < n && s[i + 1] == '\n')) s[k++] = s[i];
    s[k] = 0;
    return k;
}

/* The params of v (a JSON object) written by name into params, as the shader's block lays them out: 1, or 0 with the
   message set (an ArgumentError) */
static int apply_params(lsapi_ctx *ctx, const char *what, const FxShaderInfo *info, const ModJson *v, uint8_t *params) {
    if (!v || v->type != MOD_JSON_OBJECT) {
        modrt_message(ctx, "%sparams is an object of numbers and lists of numbers, by name", what);
        return 0;
    }
    for (const ModJson *e = v->child; e; e = e->next) {
        const FxParam *p = NULL;
        for (int i = 0; i < info->nparams && !p; i++)
            if (!strcmp(info->params[i].name, e->key)) p = &info->params[i];
        if (!p) {
            char names[400] = "";
            size_t n = 0;
            for (int i = 0; i < info->nparams && n < sizeof names - 80; i++)
                n += (size_t)snprintf(names + n, sizeof names - n, "%s%s", i ? ", " : "", info->params[i].name);
            modrt_message(ctx, "%sthe shader has no param \"%.64s\" (it has %s)", what, e->key, info->nparams ? names : "none");
            return 0;
        }
        float vals[4];
        uint32_t got = 0;
        /* (a float takes a number, never a list; a vector a list of exactly its size, never a number) */
        if (e->type == MOD_JSON_NUMBER && p->components == 1) {
            vals[got++] = (float)e->num;
        } else if (e->type == MOD_JSON_ARRAY && p->components > 1) {
            for (const ModJson *x = e->child; x && got < 5; x = x->next) {
                if (x->type != MOD_JSON_NUMBER) { got = 99; break; }
                if (got < 4) vals[got] = (float)x->num;
                got++;
            }
        }
        int finite = 1;
        for (uint32_t i = 0; i < got && i < 4; i++) finite &= isfinite(vals[i]) != 0;
        if (got != p->components || !finite) {
            if (p->components == 1) modrt_message(ctx, "%sparam \"%s\" is a number", what, p->name);
            else modrt_message(ctx, "%sparam \"%s\" is a list of %u numbers", what, p->name, p->components);
            return 0;
        }
        memcpy(params + p->offset, vals, 4 * got);
    }
    return 1;
}

static const char *const POINTS[] = {"beforeUpscale", "afterUpscale", "beforeHud"};

lsapi_status lsapi_impl_gfx_effect(lsapi_ctx *ctx, lsapi_json options, lsapi_handle *out) {
    ModRt *m = ctx->mod;
    char why[300];
    ModJson *o = mod_json_parse(options.ptr, options.len, why, sizeof why);
    const char *const what = "";
    lsapi_status st = LSAPI_E_ARGUMENT;
    char *glsl = NULL, *src = NULL;
    uint8_t *spv = NULL;
    Fx *f = NULL;
    if (!o || o->type != MOD_JSON_OBJECT) {
        modrt_message(ctx, "options is an object { shader, at?, params? }");
        goto done;
    }
    for (const ModJson *e = o->child; e; e = e->next)
        if (strcmp(e->key, "shader") && strcmp(e->key, "at") && strcmp(e->key, "params")) {
            modrt_message(ctx, "options has no field \"%.64s\" (shader, at, params)", e->key);
            goto done;
        }
    const ModJson *shader = mod_json_get(o, "shader"), *at = mod_json_get(o, "at"), *params = mod_json_get(o, "params");
    if (!shader || shader->type != MOD_JSON_STRING) {
        modrt_message(ctx, "options.shader is the path of a .glsl file in the mod's folder");
        goto done;
    }
    int point = MKWVK_FX_AFTER_UPSCALE;
    if (at) {
        point = -1;
        for (int i = 0; i < MKWVK_FX_POINTS && at->type == MOD_JSON_STRING; i++)
            if (!strcmp(at->str, POINTS[i])) point = i;
        if (point < 0) {
            modrt_message(ctx, "options.at is one of beforeUpscale, afterUpscale, beforeHud");
            goto done;
        }
    }
    const char *rel = shader->str;
    const size_t rl = strlen(rel);
    if (!path_ok(rel)) {
        modrt_message(ctx, "%.200s: not a path inside the mod's folder ('/'-separated, no '..')", rel);
        goto done;
    }
    if (rl < 5 || strcmp(rel + rl - 5, ".glsl")) {
        modrt_message(ctx, "%.200s: a shader is a .glsl file (compiled beside it into .glsl.spv by longshot-mod shaders)", rel);
        goto done;
    }
    int mine = 0;
    for (int i = 0; i < nfx; i++) mine += fxs[i]->m == m;
    if (mine >= MKWVK_FX_PER_MOD || nfx >= MKWVK_FX_MAX) {
        modrt_message(ctx, mine >= MKWVK_FX_PER_MOD ? "the mod has %d effects already: release one first"
                                                    : "the mods have %d effects already", mine >= MKWVK_FX_PER_MOD ? mine : nfx);
        st = LSAPI_E_LIMIT;
        goto done;
    }
    /* the files: the GLSL and the SPIR-V compiled from it */
    size_t glen = 0, slen = 0;
    if (!m->root || !(glsl = modrt_read_file(m->root, rel, GLSL_MAX, &glen, why, sizeof why))) {
        modrt_message(ctx, "%.200s: %s", rel, m->root ? why : "the mod has no folder");
        goto done;
    }
    char spv_rel[1100];
    snprintf(spv_rel, sizeof spv_rel, "%s.spv", rel);
    spv = (uint8_t *)modrt_read_file(m->root, spv_rel, (size_t)FX_SPIRV_MAX_WORDS * 4, &slen, why, sizeof why);
    if (!spv) {
        modrt_message(ctx, "%.200s: not compiled (%s): run longshot-mod shaders, which writes %.200s beside it", rel, why, spv_rel);
        goto done;
    }
    if (slen % 4) {
        modrt_message(ctx, "%.200s: its .spv is not SPIR-V", rel);
        goto done;
    }
    const size_t nwords = slen / 4;
    uint32_t *words = (uint32_t *)malloc(slen ? slen : 4);
    if (!words) {
        modrt_message(ctx, "out of memory");
        goto done;
    }
    memcpy(words, spv, slen);
    if (!(f = (Fx *)calloc(1, sizeof *f))) {
        free(words);
        modrt_message(ctx, "out of memory");
        goto done;
    }
    f->code = words, f->nwords = nwords;
    if (!fx_spirv_check(words, nwords, &f->info, why, sizeof why)) {
        modrt_message(ctx, "%.200s: %s", rel, why);
        goto done;
    }
    /* compiled from the .glsl as it is now: glslang's -g keeps the source in the module */
    if (!(src = (char *)malloc(GLSL_MAX + 4096))) {
        modrt_message(ctx, "out of memory");
        goto done;
    }
    const long kept = fx_spirv_source(words, nwords, src, GLSL_MAX + 4096);
    if (kept < 0) {
        modrt_message(ctx, "%.200s: its .spv keeps no source: compile it with longshot-mod shaders (glslang's -g)", rel);
        goto done;
    }
    const size_t a = lf_only(src, (size_t)kept), b = lf_only(glsl, glen);
    if (a != b || memcmp(src, glsl, a)) {
        modrt_message(ctx, "%.200s: its .spv was compiled from another version of it: run longshot-mod shaders again", rel);
        goto done;
    }
    if (params && !apply_params(ctx, what, &f->info, params, f->params)) goto done;
    if (!++next_id) ++next_id;
    f->id = next_id, f->m = m, f->point = point, f->on = 1, f->made = next_made++, f->state = MKWVK_FX_WAITING;
    snprintf(f->mod, sizeof f->mod, "%s", m->id ? m->id : "?");
    lock();
    fxs[nfx++] = f;
    changed();
    unlock();
    hos_log_at(MODRT_LOG_INFO, "mod runtime: %s: effect %u: %s at %s (%d params, %u bytes of SPIR-V)", f->mod, f->id, rel,
               POINTS[point], f->info.nparams, (unsigned)slen);
    *out = (lsapi_handle){f->id, f->id, 0};
    f = NULL;
    st = LSAPI_OK;
done:
    fx_free(f);
    free(src);
    free(spv);
    free(glsl);
    mod_json_free(o);
    return st;
}

static lsapi_status stale(lsapi_ctx *ctx) {
    modrt_message(ctx, "the effect was released");
    return LSAPI_E_STALE_HANDLE;
}

lsapi_status lsapi_impl_effect_set(lsapi_ctx *ctx, lsapi_handle self, lsapi_json params) {
    Fx *f = live(ctx->mod, self);
    if (!f) return stale(ctx);
    char why[200];
    ModJson *v = mod_json_parse(params.ptr, params.len, why, sizeof why);
    uint8_t next[MKWVK_FX_PARAM_BYTES];
    memcpy(next, f->params, sizeof next);
    const int ok = apply_params(ctx, "", &f->info, v, next);
    mod_json_free(v);
    if (!ok) return LSAPI_E_ARGUMENT;
    if (memcmp(next, f->params, sizeof next)) {
        lock();
        memcpy(f->params, next, sizeof next);
        f->revision++;
        changed();
        unlock();
    }
    return LSAPI_OK;
}

lsapi_status lsapi_impl_effect_set_enabled(lsapi_ctx *ctx, lsapi_handle self, bool enabled) {
    Fx *f = live(ctx->mod, self);
    if (!f) return stale(ctx);
    if (f->on != (int)enabled) {
        lock();
        f->on = enabled;
        f->revision++;
        if (!enabled && f->state == MKWVK_FX_RUNNING) f->state = MKWVK_FX_WAITING;
        changed();
        unlock();
    }
    return LSAPI_OK;
}

lsapi_status lsapi_impl_effect_info(lsapi_ctx *ctx, lsapi_handle self, lsapi_effect_info *out) {
    static char reason[WHY_MAX];   /* (the main thread's: the adapter copies it at once) */
    Fx *f = live(ctx->mod, self);
    if (!f) return stale(ctx);
    memset(out, 0, sizeof *out);
    lock();
    out->at = (lsapi_effect_point)f->point;
    out->enabled = f->on != 0;
    out->state = (lsapi_effect_state)f->state;
    snprintf(reason, sizeof reason, "%s", f->why);
    const uint32_t us = f->gpu_us;
    unlock();
    out->has_reason = (out->state == LSAPI_EFFECT_STATE_STOPPED || out->state == LSAPI_EFFECT_STATE_UNSUPPORTED) && reason[0];
    if (out->has_reason) out->reason = (lsapi_str){reason, strlen(reason)};
    out->has_gpu_ms = us != 0;
    out->gpu_ms = us / 1000.0;
    return LSAPI_OK;
}

/* (lock held) effect i off the list */
static void drop(int i) {
    Fx *f = fxs[i];
    memmove(&fxs[i], &fxs[i + 1], sizeof *fxs * (size_t)(nfx - i - 1));
    nfx--;
    changed();
    fx_free(f);
}

lsapi_status lsapi_impl_effect_release(lsapi_ctx *ctx, lsapi_handle self) {
    Fx *f = live(ctx->mod, self);
    if (!f) return LSAPI_OK;
    lock();
    for (int i = 0; i < nfx; i++)
        if (fxs[i] == f) {
            drop(i);
            break;
        }
    unlock();
    return LSAPI_OK;
}

void modrt_gfx_gone(ModRt *m) {
    if (!__atomic_load_n(&generation, __ATOMIC_RELAXED)) return;   /* (no effect was ever made) */
    lock();
    for (int i = nfx - 1; i >= 0; i--)
        if (fxs[i]->m == m) drop(i);
    unlock();
}

/* ---- the renderer's side (MkwVkHost version 37): any thread ---- */

uint64_t modrt_fx_generation(void) { return __atomic_load_n(&generation, __ATOMIC_ACQUIRE); }

int modrt_fx_list(MkwVkEffect *out, int cap) {
    if (!__atomic_load_n(&generation, __ATOMIC_RELAXED) || !out || cap <= 0) return 0;
    lock();
    int n = 0;
    for (int i = 0; i < nfx && n < cap; i++, n++) {
        const Fx *f = fxs[i];
        MkwVkEffect *e = &out[n];
        memset(e, 0, sizeof *e);
        e->id = f->id, e->revision = f->revision, e->point = f->point, e->on = f->on;
        e->push_bytes = f->info.push_bytes;
        memcpy(e->params, f->params, sizeof e->params);
        snprintf(e->mod, sizeof e->mod, "%s", f->mod);
    }
    unlock();
    return n;
}

size_t modrt_fx_code(uint32_t id, uint32_t *words, size_t cap) {
    if (!__atomic_load_n(&generation, __ATOMIC_RELAXED) || !id) return 0;
    size_t n = 0;
    lock();
    for (int i = 0; i < nfx; i++)
        if (fxs[i]->id == id) {
            if (words && fxs[i]->nwords <= cap) memcpy(words, fxs[i]->code, fxs[i]->nwords * 4), n = fxs[i]->nwords;
            break;
        }
    unlock();
    return n;
}

void modrt_fx_note(uint32_t id, int state, uint32_t gpu_us, const char *why) {
    if (!__atomic_load_n(&generation, __ATOMIC_RELAXED) || state < MKWVK_FX_WAITING || state > MKWVK_FX_UNSUPPORTED) return;
    lock();
    for (int i = 0; i < nfx; i++)
        if (fxs[i]->id == id) {
            Fx *f = fxs[i];
            if (f->state != MKWVK_FX_STOPPED) f->state = state;   /* (stopped stays stopped) */
            if (gpu_us) f->gpu_us = gpu_us;
            if (why && (state == MKWVK_FX_STOPPED || state == MKWVK_FX_UNSUPPORTED)) snprintf(f->why, sizeof f->why, "%s", why);
            break;
        }
    unlock();
}
