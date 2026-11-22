/* The dependency resolver: which enabled mods load, and in which order. Its algorithm, step by step, is
   assets/modding/docs/manifest.md#how-the-resolver-decides; the launcher's C# resolver follows the same steps, and both pass
   tests/mod_vectors/resolve.json. Each step decides for every mod at once against the set as it was when the step began,
   so the answer never depends on the order mods are looked at in. */
#include "mod_manifest.h"

#include <stdlib.h>
#include <string.h>

const char *mod_off_code(int reason) {
    static const char *const codes[] = {
#define X(name, code) code,
        MOD_OFF_REASONS(X)
#undef X
    };
    return reason >= 0 && reason < MOD_OFF_COUNT ? codes[reason] : "?";
}

typedef struct {
    const ModListEntry *entry;
    int index;                 /* in the list */
    const ModManifest *m;      /* the version chosen, or NULL */
    int alive;
    int reason;
    const char *other;
    /* (the cycle search) */
    int tindex, low, on_stack;
} Cand;

typedef struct {
    const ModResolveInput *in;
    Cand *c;
    int n;
    int *pending;   /* (a round's verdicts: reason + 1, or 0) */
    const char **pending_other;
} R;

static Cand *alive_of(R *r, const char *id) {
    for (int i = 0; i < r->n; i++)
        if (r->c[i].alive && !strcmp(r->c[i].m->id, id)) return &r->c[i];
    return NULL;
}
static Cand *cand_of(R *r, const char *id) {
    for (int i = 0; i < r->n; i++)
        if (!strcmp(r->c[i].entry->id, id)) return &r->c[i];
    return NULL;
}
static int installed(const ModResolveInput *in, const char *id) {
    for (int i = 0; i < in->ninstalled; i++)
        if (!strcmp(in->installed[i]->id, id)) return 1;
    return 0;
}

static void off(Cand *c, int reason, const char *other) {
    c->alive = 0, c->reason = reason, c->other = other;
}

/* Step 1: each enabled entry's manifest (a pinned version, or the newest installed) */
static void choose(R *r) {
    for (int i = 0; i < r->n; i++) {
        Cand *c = &r->c[i];
        ModVersion pin = {0, 0, 0};
        const int pinned = c->entry->version != NULL;
        if (pinned && !mod_version_parse(c->entry->version, &pin, 0)) {   /* (a pin that is no version pins nothing there) */
            off(c, MOD_OFF_VERSION_NOT_INSTALLED, NULL);
            continue;
        }
        for (int k = 0; k < r->in->ninstalled; k++) {
            const ModManifest *m = r->in->installed[k];
            if (strcmp(m->id, c->entry->id)) continue;
            if (pinned ? !mod_version_cmp(m->version, pin) && !c->m : !c->m || mod_version_cmp(m->version, c->m->version) > 0) c->m = m;
        }
        if (c->m) c->alive = 1;
        else off(c, c->entry->version && installed(r->in, c->entry->id) ? MOD_OFF_VERSION_NOT_INSTALLED : MOD_OFF_NOT_INSTALLED, NULL);
    }
}

/* Step 2: what a mod needs of this Longshot and this game, alone */
static void own_checks(R *r) {
    const ModResolveInput *in = r->in;
    for (int i = 0; i < r->n; i++) {
        Cand *c = &r->c[i];
        if (!c->alive) continue;
        const ModManifest *m = c->m;
        if (m->has_api && (m->api_major != in->api_major ||
                           (in->api_major == 0 ? m->api_minor != in->api_minor : m->api_minor > in->api_minor))) {
            off(c, MOD_OFF_API, NULL);
            continue;
        }
        for (int d = 0; d < m->ndeps && c->alive; d++)
            if (!strcmp(m->deps[d].id, "longshot") && !mod_version_satisfies(in->longshot, m->deps[d].op, m->deps[d].version))
                off(c, MOD_OFF_LONGSHOT, "longshot");
        if (!c->alive) continue;
        if (in->game_build && !(m->nbuilds == 1 && !strcmp(m->builds[0], "*"))) {
            int found = 0;
            for (int b = 0; b < m->nbuilds; b++) found |= !strcmp(m->builds[b], in->game_build);
            if (!found) {
                off(c, MOD_OFF_GAME_BUILD, in->game_build);
                continue;
            }
        }
        if (in->features)
            for (int q = 0; q < m->nrequires && c->alive; q++) {
                int found = 0;
                for (int f = 0; f < in->nfeatures; f++) found |= !strcmp(in->features[f], m->requires[q]);
                if (!found) off(c, MOD_OFF_FEATURE, m->requires[q]);
            }
    }
}

/* Every verdict of a round applied at once: 1 when any mod went off */
static int apply(R *r) {
    int any = 0;
    for (int i = 0; i < r->n; i++)
        if (r->pending[i]) {
            off(&r->c[i], r->pending[i] - 1, r->pending_other[i]);
            r->pending[i] = 0;
            any = 1;
        }
    return any;
}

/* Step 3: rounds, until a round takes no mod off: a required mod missing, off, failed or at a version it does not take;
   an optional mod that loads at a version it does not take */
static void dependencies(R *r) {
    do {
        for (int i = 0; i < r->n; i++) {
            const Cand *c = &r->c[i];
            if (!c->alive) continue;
            for (int d = 0; d < c->m->ndeps && !r->pending[i]; d++) {
                const ModDep *dep = &c->m->deps[d];
                if (dep->kind == MOD_DEP_INCOMPATIBLE || !strcmp(dep->id, "longshot")) continue;
                const Cand *t = alive_of(r, dep->id);
                int reason = -1;
                if (dep->kind == MOD_DEP_REQUIRED || dep->kind == MOD_DEP_UNORDERED) {
                    if (!t) reason = !installed(r->in, dep->id) ? MOD_OFF_DEPENDENCY_MISSING :
                                     !cand_of(r, dep->id) ? MOD_OFF_DEPENDENCY_DISABLED : MOD_OFF_DEPENDENCY_FAILED;
                    else if (!mod_version_satisfies(t->m->version, dep->op, dep->version)) reason = MOD_OFF_DEPENDENCY_VERSION;
                } else if (t && !mod_version_satisfies(t->m->version, dep->op, dep->version)) reason = MOD_OFF_DEPENDENCY_VERSION;
                if (reason >= 0) r->pending[i] = reason + 1, r->pending_other[i] = dep->id;
            }
        }
    } while (apply(r));
}

/* Step 4: conflicts among the mods still loading, all at once: a mod that names a loading mod incompatible, and every
   mod that claims what another loading mod claims */
static void conflicts(R *r) {
    for (int i = 0; i < r->n; i++) {
        const Cand *c = &r->c[i];
        if (!c->alive) continue;
        for (int d = 0; d < c->m->ndeps && !r->pending[i]; d++) {
            const ModDep *dep = &c->m->deps[d];
            const Cand *t;
            if (dep->kind == MOD_DEP_INCOMPATIBLE && (t = alive_of(r, dep->id)))
                r->pending[i] = MOD_OFF_INCOMPATIBLE + 1, r->pending_other[i] = t->m->id;
        }
        for (int k = 0; k < c->m->nclaims && !r->pending[i]; k++)
            for (int j = 0; j < r->n && !r->pending[i]; j++) {
                const Cand *o = &r->c[j];
                if (j == i || !o->alive) continue;
                for (int q = 0; q < o->m->nclaims; q++)
                    if (!strcmp(o->m->claims[q], c->m->claims[k])) {
                        r->pending[i] = MOD_OFF_CLAIM + 1, r->pending_other[i] = o->m->id;
                        break;
                    }
            }
    }
    apply(r);
}

/* An ordering edge: c's dependency that loads first (required, optional, hidden; not ~, not !) */
static const Cand *edge(R *r, const Cand *c, int d) {
    const ModDep *dep = &c->m->deps[d];
    if (dep->kind == MOD_DEP_INCOMPATIBLE || dep->kind == MOD_DEP_UNORDERED || !strcmp(dep->id, "longshot")) return NULL;
    return alive_of(r, dep->id);
}

/* Tarjan's strongly connected components over the ordering edges: the members of every component of two or more mods
   are marked (pending, CYCLE, naming a member they depend on) */
static void strong(R *r, int v, int *counter, int *stack, int *top) {
    Cand *c = &r->c[v];
    c->tindex = c->low = ++*counter;
    stack[(*top)++] = v, c->on_stack = 1;
    for (int d = 0; d < c->m->ndeps; d++) {
        const Cand *t = edge(r, c, d);
        if (!t) continue;
        const int w = (int)(t - r->c);
        if (!r->c[w].tindex) {
            strong(r, w, counter, stack, top);
            if (r->c[w].on_stack && r->c[w].low < c->low) c->low = r->c[w].low;   /* (a finished component is not c's) */
        } else if (r->c[w].on_stack && r->c[w].tindex < c->low) c->low = r->c[w].tindex;
    }
    if (c->low != c->tindex) return;
    int size = 0, w;
    do {
        w = stack[--*top];
        r->c[w].on_stack = 0;
        r->c[w].low = -v - 1;   /* (the component: its root, negated, so a member can tell its own) */
        size++;
    } while (w != v);
    if (size < 2) return;
    for (int i = 0; i < r->n; i++) {
        if (r->c[i].low != -v - 1) continue;
        for (int d = 0; d < r->c[i].m->ndeps; d++) {
            const Cand *t = edge(r, &r->c[i], d);
            if (t && t->low == -v - 1) {
                r->pending[i] = MOD_OFF_CYCLE + 1, r->pending_other[i] = t->m->id;
                break;
            }
        }
    }
}

/* Step 5: cycles off, then step 3 again; until there is no cycle */
static int cycles(R *r, int *stack) {
    for (;;) {
        for (int i = 0; i < r->n; i++) r->c[i].tindex = 0, r->c[i].low = 0, r->c[i].on_stack = 0;
        int counter = 0, top = 0;
        for (int i = 0; i < r->n; i++)
            if (r->c[i].alive && !r->c[i].tindex) strong(r, i, &counter, stack, &top);
        if (!apply(r)) return 1;
        dependencies(r);
    }
}

int mod_resolve(const ModResolveInput *in, ModResolveResult *out) {
    memset(out, 0, sizeof *out);
    R r = {in, NULL, 0, NULL, NULL};
    const int cap = in->nlist ? in->nlist : 1;
    r.c = (Cand *)calloc((size_t)cap, sizeof *r.c);
    r.pending = (int *)calloc((size_t)cap, sizeof *r.pending);
    r.pending_other = (const char **)calloc((size_t)cap, sizeof *r.pending_other);
    int *stack = (int *)calloc((size_t)cap, sizeof *stack);
    out->order = (const ModManifest **)calloc((size_t)cap, sizeof *out->order);
    out->off = (ModOff *)calloc((size_t)cap, sizeof *out->off);
    int ok = r.c && r.pending && r.pending_other && stack && out->order && out->off;
    /* the enabled entries; an id's first entry is the mod's (a later one is ignored, as mods.json's reader does) */
    for (int i = 0; ok && i < in->nlist; i++) {
        if (!in->list[i].enabled) continue;
        int seen = 0;
        for (int j = 0; j < i; j++) seen |= !strcmp(in->list[j].id, in->list[i].id);
        if (seen) continue;
        r.c[r.n].entry = &in->list[i], r.c[r.n].index = i;
        r.n++;
    }
    if (ok) {
        choose(&r);
        own_checks(&r);
        dependencies(&r);
        conflicts(&r);
        dependencies(&r);
        cycles(&r, stack);
        /* Step 6: the order: a mod whose ordering dependencies have all been placed, the first in the list first */
        int *placed = (int *)calloc((size_t)cap, sizeof *placed);
        if (!placed) ok = 0;
        for (;;) {
            int pick = -1;
            for (int i = 0; ok && i < r.n && pick < 0; i++) {
                if (!r.c[i].alive || placed[i]) continue;
                int ready = 1;
                for (int d = 0; d < r.c[i].m->ndeps && ready; d++) {
                    const Cand *t = edge(&r, &r.c[i], d);
                    if (t && !placed[t - r.c]) ready = 0;
                }
                if (ready) pick = i;   /* (r.c is in the list's order) */
            }
            if (pick < 0) break;
            placed[pick] = 1;
            out->order[out->norder++] = r.c[pick].m;
        }
        free(placed);
        for (int i = 0; ok && i < r.n; i++) {
            if (r.c[i].alive) continue;
            ModOff *o = &out->off[out->noff++];
            o->id = r.c[i].entry->id;
            o->reason = r.c[i].reason;
            if (r.c[i].other) {
                const size_t n = strlen(r.c[i].other) + 1;
                if (!(o->other = (char *)malloc(n))) ok = 0;
                else memcpy(o->other, r.c[i].other, n);
            }
        }
    }
    free(r.c), free(r.pending), free(r.pending_other), free(stack);
    if (!ok) mod_resolve_free(out);
    return ok;
}

void mod_resolve_free(ModResolveResult *r) {
    for (int i = 0; i < r->noff; i++) free(r->off[i].other);
    free(r->off);
    free(r->order);
    memset(r, 0, sizeof *r);
}
