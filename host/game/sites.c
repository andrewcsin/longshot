/* (longshot) The hook sites' flags and callback slots, each site's chain (its handlers, its own callback and its
   subscribers), the vslot sites' thunks, and the data rules' values and tables (host/game/sites.h has what they are;
   docs/dev/reference/hooks.md the whole). */
#include "sites.h"
#include "phases.h"

#include <stdlib.h>
#include <string.h>

int hos_site_none(Ctx *A64_NOESC c) { (void)c; return 0; }

/* (a replaced bl's hook stores the function the lift calls there before the callback: sites.h) */
_Thread_local uint64_t hos_site_callee;

/* (each site's pair, named as the lifted hook names them; the engine's own sites on from the start: no start-up order.
   A value's or a table's storage is where the feature that owns it defines it: the symbol sites.def names) */
#define HOS_SITE(id, name) volatile uint8_t hos_site_on_##id; HosSiteFn volatile hos_site_fn_##id = hos_site_none;
#define HOS_SITE_ENGINE(id, name, fn) volatile uint8_t hos_site_on_##id = 1; HosSiteFn volatile hos_site_fn_##id = fn;
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol)
#define HOS_VSLOT(id, name) HOS_SITE(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT

enum {
#define HOS_SITE(id, name) SITE_I_##id,
#define HOS_SITE_ENGINE(id, name, fn) HOS_SITE(id, name)
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol)
#define HOS_VSLOT(id, name) HOS_SITE(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT
    SITE_I_COUNT
};

/* ---- a site's chain ----

   One mechanism for everything that runs at a site, published whole as one Chain:
     - its handlers (hos_site_add), outermost, lowest priority first, the earlier added first among equals; each runs the
       rest with hos_site_next and answers what it wants (MixinExtras' wrap handlers);
     - then its core, innermost: its own callback (the owner: the engine's HOS_SITE_ENGINE fn from the start, or the one
       hos_site_set gives) and its subscribers (hos_site_subscribe), called in order (the owner at order 0, then by their
       order, then by when they came), with one answerer, the first in that order that asks (the owner when there is one).
       The core's answer is the answerer's; hos_site_next in the core answers 0 (it is the chain's end).
   What a hook calls is worked out whenever any of them changes (publish), under chain_lock:
     - nothing: the flag off and the slot hos_site_none;
     - no handler and the owner alone: the owner's callback in the slot itself, as before (one indirect call);
     - otherwise: the site's dispatcher in the slot, which runs the chain with the thread's cursor at its first link.
   A chain is never written once published. The one it replaced is retired with the site's reader count and freed once
   that count is seen at 0 (the argument of hos_table_publish's tables, docs/dev/reference/hooks.md#when-a-replaced-table-is-freed):
   a dispatcher counts itself in for the whole chain, hos_site_next's calls included. With nothing but the engine's own
   callbacks, nothing here is reached by a hook (parity gate 5) */
static HosSiteFn owner_fn[SITE_I_COUNT + 1] = {   /* (under chain_lock) */
#define HOS_SITE(id, name) NULL,
#define HOS_SITE_ENGINE(id, name, fn) fn,
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol)
#define HOS_VSLOT(id, name) HOS_SITE(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT
    NULL
};

typedef struct {   /* (a handler hos_site_add gave) */
    int handle, priority;
    HosSiteFn fn;
} Handler;
typedef struct {   /* (a subscriber hos_site_subscribe gave) */
    int handle;                 /* (0: the owner's place in a rebuild of the core) */
    uint32_t order, seq;
    int flags;
    HosSiteSubFn fn;
    HosSiteFn plain;            /* (the owner's: a plain callback) */
    void *user;
    char who[64];
} Sub;
static Handler handlers[SITE_I_COUNT + 1][HOS_SITE_HANDLERS];
static int nhandlers[SITE_I_COUNT + 1];
static Sub subs[SITE_I_COUNT + 1][HOS_SITE_SUBS];
static int nsubs[SITE_I_COUNT + 1];
static uint32_t next_seq;
static int next_handle;   /* (hos_site_add's and hos_site_subscribe's handles: one count, never the same twice) */
static volatile long chain_lock;   /* (the writers': hos_site_set, _add, _remove, _subscribe, _unsubscribe. A hook never takes it) */

typedef struct {
    HosSiteSubFn fn;
    HosSiteFn plain;
    void *user;
    int answers;
} Entry;
typedef struct {
    int site;
    int nwraps;                       /* (the handlers, outermost first) */
    HosSiteFn wrap[HOS_SITE_HANDLERS];
    int ncore;                        /* (the owner and the subscribers, in order) */
    Entry core[HOS_SITE_SUBS];
} Chain;
static const Chain *volatile chains[SITE_I_COUNT + 1];
static volatile uint32_t chain_readers[SITE_I_COUNT + 1];
static char answerer[SITE_I_COUNT + 1][64];   /* (under chain_lock: the who of the site's answerer, "" with none) */
static struct {
    Chain *chain;
    int site;
} retired_chains[64];
static int nretired_chains;

static HosSiteClashFn volatile clash_fn;
static struct {
    int site;
    char holder[64], refused[64];
} clashes[64];
static int nclashes;

static void lock_chains(void) { while (__sync_lock_test_and_set(&chain_lock, 1)) {} }
static void unlock_chains(void) { __sync_lock_release(&chain_lock); }

typedef struct {
    const Chain *chain;
    int i;   /* (the link running: 0 .. nwraps - 1 a handler, nwraps the core) */
} Cursor;
static _Thread_local Cursor cursor;   /* (the chain this thread's handler runs in, and which link: hos_site_next) */

/* (the link at the cursor: a handler, or the core in order with its answerer's answer) */
static int step(Ctx *A64_NOESC c) {
    const Chain *ch = cursor.chain;
    if (cursor.i < ch->nwraps) return ch->wrap[cursor.i](c);
    int answer = 0;
    for (int k = 0; k < ch->ncore; k++) {
        const Entry *e = &ch->core[k];
        const int r = e->plain ? e->plain(c) : e->fn(c, e->user, ch->site, e->answers);
        if (e->answers) answer = r;
    }
    return answer;
}

static int dispatch(int i, Ctx *A64_NOESC c) {
    __atomic_add_fetch(&chain_readers[i], 1, __ATOMIC_SEQ_CST);
    const Chain *ch = __atomic_load_n(&chains[i], __ATOMIC_SEQ_CST);
    int r = 0;
    if (ch) {
        const Cursor saved = cursor;   /* (a hook inside a handler's call runs its own chain, then this one goes on) */
        cursor = (Cursor){ch, 0};
        r = step(c);
        cursor = saved;
    }
    __atomic_sub_fetch(&chain_readers[i], 1, __ATOMIC_RELEASE);
    return r;
}

int hos_site_next(Ctx *A64_NOESC c) {
    const Cursor saved = cursor;
    if (!saved.chain || saved.i >= saved.chain->nwraps) return 0;   /* (outside a handler, or in the core: the end) */
    cursor.i = saved.i + 1;
    const int r = step(c);
    cursor = saved;
    return r;
}

#define HOS_SITE(id, name) static int disp_##id(Ctx *A64_NOESC c) { return dispatch(SITE_I_##id, c); }
#define HOS_SITE_ENGINE(id, name, fn) HOS_SITE(id, name)
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol)
#define HOS_VSLOT(id, name) HOS_SITE(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT

/* ---- vslot sites: the thunk in the game's vtable ----

   The lift wrote each vslot site's slot (a guest address in a vtable) and the method it holds (a64_table.c's
   hos_vslot_resolved, nx2/hooks.py place_vslots); a build with none links this file's weak stand-in. While the site's
   chain has anything to run, its slot holds the guest address of a host call (host/hos_hostcall.c: a64_lookup finds it as
   a plain host function, so each virtual call site caches it as it caches a lifted function) whose handler is the site's
   thunk: the site's callback and the method, called as the guest's call would (x30 is the caller's, as the call set it).
   The slot is written with one compare-and-swap, the method for the thunk and back, so a slot that holds anything else
   (another build, a mod's write) is never taken. Guest memory through HOS_SITES_GUEST_PTR (its tests map their own) */
#ifndef HOS_SITES_GUEST_PTR
#define HOS_SITES_GUEST_PTR(a) ((void *)A64_PTR(a))
#endif
uint64_t hos_hostcall(const char *name, void (*fn)(Ctx *c, void *user), void *user);   /* (host/hos_hostcall.c) */

__attribute__((weak)) const char *const *hos_vslot_resolved(const uint64_t **at) {
    *at = NULL;
    return NULL;
}

/* (unused: a list with no HOS_VSLOT line has no thunk to call it) */
__attribute__((unused)) static void vslot_visit(int i, Ctx *A64_NOESC c);
#define HOS_SITE(id, name)
#define HOS_SITE_ENGINE(id, name, fn)
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol)
#define HOS_VSLOT(id, name) \
    static void vthunk_##id(Ctx *A64_NOESC c, void *user) { (void)user; vslot_visit(SITE_I_##id, c); }
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT

typedef struct {
    const char *name;
    volatile uint8_t *on;
    HosSiteFn volatile *fn;
    HosSiteFn disp;
    void (*thunk)(Ctx *A64_NOESC c, void *user);   /* (a vslot site's; NULL for the others) */
} Site;

static const Site sites[] = {
#define HOS_SITE(id, name) {name, &hos_site_on_##id, &hos_site_fn_##id, disp_##id, NULL},
#define HOS_SITE_ENGINE(id, name, fn) HOS_SITE(id, name)
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol)
#define HOS_VSLOT(id, name) {name, &hos_site_on_##id, &hos_site_fn_##id, disp_##id, vthunk_##id},
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT
    {NULL, NULL, NULL, NULL, NULL}
};

typedef struct {
    uint64_t slot, method, thunk;   /* (guest addresses; thunk 0 until first taken) */
    A64Fn call;                     /* (the method's lifted function) */
    int form;                       /* (HOS_FORM_VSLOT_ENTRY or _RETURN) */
    int known;                      /* (1: the build has it; -1: looked for, not there) */
    volatile int held;              /* (the slot holds the thunk) */
} Vslot;
static Vslot vslots[SITE_I_COUNT + 1];

__attribute__((unused)) static void vslot_visit(int i, Ctx *A64_NOESC c) {
    const Site *s = &sites[i];
    const Vslot *v = &vslots[i];
    if (v->form == HOS_FORM_VSLOT_RETURN) {
        v->call(c);
        if (__atomic_load_n(s->on, __ATOMIC_ACQUIRE)) (*s->fn)(c);
        return;
    }
    if (__atomic_load_n(s->on, __ATOMIC_ACQUIRE)) (*s->fn)(c);
    v->call(c);
}

/* (under chain_lock) the build's slot and method for the site, once */
static Vslot *vslot_of(int i) {
    Vslot *v = &vslots[i];
    if (!sites[i].thunk) return NULL;
    if (!v->known) {
        v->known = -1;
        const uint64_t *at = NULL;
        const char *const *names = hos_vslot_resolved(&at);
        HosSiteForm f;
        for (int k = 0; names && at && names[k]; k++)
            if (!strcmp(names[k], sites[i].name) && hos_site_form(i, &f) &&
                (f.form == HOS_FORM_VSLOT_ENTRY || f.form == HOS_FORM_VSLOT_RETURN)) {
                v->slot = at[2 * k], v->method = at[2 * k + 1], v->form = f.form;
                v->call = a64_lookup(v->method);
                if (v->call) v->known = 1;
            }
    }
    return v->known > 0 ? v : NULL;
}

/* (under chain_lock) the thunk into the slot (on) or the method back (off): 1 when the slot is as asked */
static int vslot_hold(int i, int on) {
    Vslot *v = vslot_of(i);
    if (!v) return !on;
    if (on == v->held) return 1;
    if (!v->thunk) v->thunk = hos_hostcall(sites[i].name, sites[i].thunk, NULL);
    uint64_t *p = (uint64_t *)HOS_SITES_GUEST_PTR(v->slot);
    uint64_t want = on ? v->method : v->thunk;
    if (!v->thunk || !p || !__atomic_compare_exchange_n(p, &want, on ? v->thunk : v->method, 0, __ATOMIC_SEQ_CST,
                                                         __ATOMIC_SEQ_CST))
        return 0;
    v->held = on;
    return 1;
}

int hos_vslot_where(int site, uint64_t *slot, uint64_t *method) {
    if (site < 0 || site >= SITE_I_COUNT) return 0;
    lock_chains();
    const Vslot *v = vslot_of(site);
    if (v) *slot = v->slot, *method = v->method;
    unlock_chains();
    return v != NULL;
}

/* ---- the forms (host/game/sites_forms.h) ---- */
typedef struct {
    const char *name;
    int form, flags;
    const char *args;
} Form;
static const Form forms[] = {
#define HOS_SITE_FORM(name, form, flags, args) {name, form, flags, args},
#include "sites_forms.h"
#undef HOS_SITE_FORM
    {NULL, 0, 0, NULL}
};

int hos_site_form(int site, HosSiteForm *out) {
    if (site < 0 || site >= SITE_I_COUNT) return 0;
    for (const Form *f = forms; f->name; f++)
        if (!strcmp(f->name, sites[site].name)) {
            out->form = f->form;
            out->serial = (f->flags & HOS_SITE_SERIAL) != 0;
            out->reads_answer = (f->form == HOS_FORM_ENTRY && (f->flags & HOS_SITE_CAN_RETURN)) || f->form == HOS_FORM_BRANCH ||
                                f->form == HOS_FORM_ALLOW || f->form == HOS_FORM_JUMP;
            out->args = f->args;
            return 1;
        }
    return 0;
}

/* ---- the chain worked out again ---- */

/* (under chain_lock) a clash told once a pair */
static void clash(int i, const char *holder, const char *refused) {
    for (int k = 0; k < nclashes; k++)
        if (clashes[k].site == i && !strcmp(clashes[k].holder, holder) && !strcmp(clashes[k].refused, refused)) return;
    if (nclashes < (int)(sizeof clashes / sizeof clashes[0])) {
        clashes[nclashes].site = i;
        strncpy(clashes[nclashes].holder, holder, sizeof clashes[0].holder - 1);
        strncpy(clashes[nclashes].refused, refused, sizeof clashes[0].refused - 1);
        nclashes++;
    }
    const HosSiteClashFn f = __atomic_load_n(&clash_fn, __ATOMIC_ACQUIRE);
    if (f) f(i, holder, refused);
}

static void reclaim_chains(void) {
    int kept = 0;
    for (int k = 0; k < nretired_chains; k++) {
        if (__atomic_load_n(&chain_readers[retired_chains[k].site], __ATOMIC_SEQ_CST)) retired_chains[kept++] = retired_chains[k];
        else free(retired_chains[k].chain);
    }
    nretired_chains = kept;
}

/* (under chain_lock) site i's chain, slot and flag from its handlers, owner and subscribers */
static void publish(int i) {
    const Site *s = &sites[i];
    Chain *ch = (Chain *)calloc(1, sizeof *ch);
    if (!ch) return;   /* (no memory: the site keeps what it had) */
    ch->site = i;
    /* (the handlers by priority, stable: the earlier added first among equals) */
    {
        int order[HOS_SITE_HANDLERS], n = nhandlers[i];
        for (int k = 0; k < n; k++) {
            int j = k;
            while (j > 0 && handlers[i][order[j - 1]].priority > handlers[i][k].priority) order[j] = order[j - 1], j--;
            order[j] = k;
        }
        for (int k = 0; k < n; k++) ch->wrap[k] = handlers[i][order[k]].fn;
        ch->nwraps = n;
    }
    /* (the core: the owner first at order 0, then the subscribers by order, then by when they came) */
    Sub all[HOS_SITE_SUBS + 1];
    int n = 0;
    if (owner_fn[i]) {
        memset(&all[n], 0, sizeof all[n]);
        all[n].order = HOS_SITE_ORDER_ENGINE, all[n].flags = HOS_SITE_ANSWER, all[n].plain = owner_fn[i];
        strcpy(all[n].who, "engine");
        n++;
    }
    for (int k = 0; k < nsubs[i]; k++) {
        int at = n++;
        while (at > 0 && (all[at - 1].order > subs[i][k].order ||
                          (all[at - 1].order == subs[i][k].order && all[at - 1].handle && all[at - 1].seq > subs[i][k].seq)))
            all[at] = all[at - 1], at--;
        all[at] = subs[i][k];
    }
    int holder = -1;
    answerer[i][0] = 0;
    for (int k = 0; k < n; k++) {
        int answers = 0;
        if (all[k].flags & HOS_SITE_ANSWER) {
            if (holder < 0) {
                holder = k, answers = 1;
                strcpy(answerer[i], all[k].who);
            } else {
                clash(i, all[holder].who, all[k].who);
                if (!(all[k].flags & HOS_SITE_READ_IF_OUTRANKED)) continue;
            }
        }
        ch->core[ch->ncore++] = (Entry){all[k].fn, all[k].plain, all[k].user, answers};
    }
    const int live = ch->nwraps + ch->ncore;
    if (s->thunk) vslot_hold(i, live > 0);   /* (a vslot site: the thunk in the slot while its chain has anything) */
    /* (the chain first, then the slot, then the flag: a hook that sees the flag calls a callback that has what it needs;
       off, the flag first) */
    Chain *old = (Chain *)__atomic_exchange_n(&chains[i], live ? ch : NULL, __ATOMIC_SEQ_CST);
    if (!live) {
        __atomic_store_n(s->on, 0, __ATOMIC_RELEASE);
        __atomic_store_n(s->fn, hos_site_none, __ATOMIC_RELEASE);
        free(ch);
    } else {
        const int plain = !ch->nwraps && ch->ncore == 1 && ch->core[0].plain && ch->core[0].answers;
        __atomic_store_n(s->fn, plain ? ch->core[0].plain : s->disp, __ATOMIC_RELEASE);
        __atomic_store_n(s->on, 1, __ATOMIC_RELEASE);
    }
    if (old) {
        if (nretired_chains < (int)(sizeof retired_chains / sizeof retired_chains[0]))
            retired_chains[nretired_chains].chain = old, retired_chains[nretired_chains++].site = i;
        /* (past 64 waiting for their readers an old chain stays allocated: never freed early) */
    }
    reclaim_chains();
}

static const Site *find(const char *name) {
    for (const Site *s = sites; name && s->name; s++)
        if (!strcmp(s->name, name)) return s;
    return NULL;
}

int hos_site_set(const char *name, HosSiteFn fn) {
    const Site *s = find(name);
    if (!s) return 0;
    const int i = (int)(s - sites);
    lock_chains();
    int ok = 1;
    if (fn && s->thunk && !vslot_of(i)) ok = 0;   /* (a vslot site the build has no slot for) */
    if (ok) {
        const HosSiteFn before = owner_fn[i];
        owner_fn[i] = fn;
        publish(i);
        if (fn && s->thunk && !vslots[i].held) {   /* (its slot held something else: not taken) */
            owner_fn[i] = before;
            publish(i);
            ok = 0;
        }
    }
    unlock_chains();
    return ok;
}

HosSiteFn hos_site_get(const char *name) {
    const Site *s = find(name);
    if (!s) return NULL;
    lock_chains();
    const HosSiteFn o = owner_fn[s - sites];
    unlock_chains();
    return o ? o : hos_site_none;
}

int hos_site_add(const char *name, HosSiteFn fn, int priority) {
    const Site *s = find(name);
    if (!s || !fn) return 0;
    const int i = (int)(s - sites);
    int h = 0;
    lock_chains();
    if (nhandlers[i] < HOS_SITE_HANDLERS && (!s->thunk || vslot_of(i))) {
        Handler *x = &handlers[i][nhandlers[i]++];
        x->handle = h = ++next_handle, x->priority = priority, x->fn = fn;
        publish(i);
        if (s->thunk && !vslots[i].held) {   /* (the slot held something else: not taken, the handler gone) */
            nhandlers[i]--;
            publish(i);
            clash(i, "the game's vtable slot (it does not hold the method the build found)", "a handler");
            h = 0;
        }
    }
    unlock_chains();
    return h;
}

int hos_site_remove(int handle) {
    if (handle <= 0) return 0;
    lock_chains();
    int done = 0;
    for (int i = 0; i < SITE_I_COUNT && !done; i++)
        for (int k = 0; k < nhandlers[i]; k++)
            if (handlers[i][k].handle == handle) {
                memmove(&handlers[i][k], &handlers[i][k + 1], (size_t)(nhandlers[i] - k - 1) * sizeof handlers[i][0]);
                nhandlers[i]--;
                publish(i);
                done = 1;
                break;
            }
    unlock_chains();
    return done;
}

int hos_site_subscribe(int site, uint32_t order, const char *who, int flags, HosSiteSubFn fn, void *user) {
    if (site < 0 || site >= SITE_I_COUNT || !fn) return 0;
    lock_chains();
    int h = 0;
    if (nsubs[site] < HOS_SITE_SUBS - 1 && (!sites[site].thunk || vslot_of(site))) {
        Sub *x = &subs[site][nsubs[site]++];
        memset(x, 0, sizeof *x);
        x->handle = h = ++next_handle, x->order = order, x->seq = ++next_seq, x->flags = flags, x->fn = fn, x->user = user;
        strncpy(x->who, who && *who ? who : "?", sizeof x->who - 1);
        publish(site);
        if (sites[site].thunk && !vslots[site].held) {   /* (the slot held something else: not taken, the subscriber gone) */
            nsubs[site]--;
            publish(site);
            clash(site, "the game's vtable slot (it does not hold the method the build found)", x->who);
            h = 0;
        }
    }
    unlock_chains();
    return h;
}

int hos_site_unsubscribe(int handle) {
    if (handle <= 0) return 0;
    lock_chains();
    int done = 0;
    for (int i = 0; i < SITE_I_COUNT && !done; i++)
        for (int k = 0; k < nsubs[i]; k++)
            if (subs[i][k].handle == handle) {
                memmove(&subs[i][k], &subs[i][k + 1], (size_t)(nsubs[i] - k - 1) * sizeof subs[i][0]);
                nsubs[i]--;
                publish(i);
                done = 1;
                break;
            }
    unlock_chains();
    return done;
}

const char *hos_site_answerer(int site, char *who, size_t cap) {
    if (site < 0 || site >= SITE_I_COUNT || !cap) return NULL;
    lock_chains();
    const int any = answerer[site][0] != 0;
    if (any) {
        strncpy(who, answerer[site], cap - 1);
        who[cap - 1] = 0;
    }
    unlock_chains();
    return any ? who : NULL;
}

void hos_site_clash_handler(HosSiteClashFn fn) { __atomic_store_n(&clash_fn, fn, __ATOMIC_RELEASE); }

int hos_site_index(const char *name) {
    const Site *s = find(name);
    return s ? (int)(s - sites) : -1;
}

int hos_site_count(void) { return (int)(sizeof sites / sizeof sites[0]) - 1; }

const char *hos_site_name(int i) { return i >= 0 && i < hos_site_count() ? sites[i].name : NULL; }

/* ---- data rules: values and tables ---- */
typedef struct {
    const char *name;
    volatile void *at;
    unsigned size;
} Value;

static const Value values[] = {
#define HOS_SITE(id, name)
#define HOS_SITE_ENGINE(id, name, fn)
#define HOS_VALUE(id, name, type, symbol) {name, &symbol, sizeof(type)},
#define HOS_TABLE(id, name, symbol)
#define HOS_VSLOT(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT
    {NULL, NULL, 0}
};

int hos_value_set(const char *name, uint64_t v) {
    for (const Value *x = values; name && x->name; x++) {
        if (strcmp(x->name, name)) continue;
        switch (x->size) {   /* (one store, which the hook's one load sees whole) */
        case 1: __atomic_store_n((volatile uint8_t *)x->at, (uint8_t)v, __ATOMIC_RELEASE); break;
        case 2: __atomic_store_n((volatile uint16_t *)x->at, (uint16_t)v, __ATOMIC_RELEASE); break;
        case 4: __atomic_store_n((volatile uint32_t *)x->at, (uint32_t)v, __ATOMIC_RELEASE); break;
        default: __atomic_store_n((volatile uint64_t *)x->at, v, __ATOMIC_RELEASE); break;
        }
        return 1;
    }
    return 0;
}

typedef struct {
    const char *name;
    const void *volatile *at;
    volatile uint32_t *readers;
} Table;

/* (each table's readers: the hooks in it now, hos_table_enter / hos_table_leave) */
#define HOS_SITE(id, name)
#define HOS_SITE_ENGINE(id, name, fn)
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol) volatile uint32_t hos_table_readers_##id;
#define HOS_VSLOT(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT

static const Table tables[] = {
#define HOS_SITE(id, name)
#define HOS_SITE_ENGINE(id, name, fn)
#define HOS_VALUE(id, name, type, symbol)
#define HOS_TABLE(id, name, symbol) {name, &symbol, &hos_table_readers_##id},
#define HOS_VSLOT(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT
    {NULL, NULL, NULL}
};

/* (the tables replaced, each with its table's readers: freed once those have been seen at 0 after the replacement) */
typedef struct {
    void *table;
    volatile uint32_t *readers;
} Retired;
static Retired retired[256];
static int nretired;
static volatile long retire_lock;   /* (the publishers' and the reclaim's: the hooks never take it) */
static int reclaim_phase;           /* (the acquire phase's handle, added at the first retirement: under retire_lock) */

static void reclaim_at_phase(void *user, uint64_t frame) {
    (void)user, (void)frame;
    hos_tables_reclaim();
}

void hos_tables_reclaim(void) {
    while (__sync_lock_test_and_set(&retire_lock, 1)) {}
    int kept = 0;
    for (int i = 0; i < nretired; i++) {
        /* (seq_cst, as the readers' enter and the publisher's exchange, which this thread's lock orders before it) */
        if (__atomic_load_n(retired[i].readers, __ATOMIC_SEQ_CST)) retired[kept++] = retired[i];
        else free(retired[i].table);
    }
    nretired = kept;
    __sync_lock_release(&retire_lock);
}

int hos_table_publish(const char *name, const void *table) {
    for (const Table *t = tables; name && t->name; t++) {
        if (strcmp(t->name, name)) continue;
        const void *old = __atomic_exchange_n(t->at, table, __ATOMIC_SEQ_CST);
        if (old) {
            int add = 0;
            while (__sync_lock_test_and_set(&retire_lock, 1)) {}
            if (nretired < (int)(sizeof retired / sizeof retired[0])) retired[nretired++] = (Retired){(void *)old, t->readers};
            /* (past 256 waiting for their readers the old table stays allocated: never freed early) */
            if (!__atomic_load_n(&reclaim_phase, __ATOMIC_RELAXED)) __atomic_store_n(&reclaim_phase, -1, __ATOMIC_RELAXED), add = 1;
            __sync_lock_release(&retire_lock);
            /* (the phase table's own lock is not taken under ours. Order 20: the engine's range, host/game/phases.h) */
            if (add)   /* (0 when the phase's table is full: the next retirement tries again) */
                __atomic_store_n(&reclaim_phase, game_phase_add(GAME_PHASE_ACQUIRE, 20, reclaim_at_phase, NULL), __ATOMIC_RELAXED);
            hos_tables_reclaim();
        }
        return 1;
    }
    return 0;
}
