/* (longshot) Hook sites: the handlers attached to each, by name (host/hook_sites.h; the sites: nx2/hooks.py).

   a64_sites.c, which the lift writes, names this lift's sites in order and holds a byte for each (hos_sites), which the
   lifted code reads before it calls hos_site_call: set while the site has a handler, so a site with none costs a load and
   a predicted branch. Handlers are attached before the game's threads start (the features', below) and never removed,
   so the call reads the table without a lock. */
#include "hook_sites.h"
#include <stdio.h>
#include <string.h>

extern const unsigned a64_site_count;
extern const char *const a64_site_names[];
extern const unsigned char a64_site_entry[];
extern volatile unsigned char hos_sites[];

enum { SITES_MAX = 512, SITE_HANDLERS = 8 };

static struct {
    hos_site_fn fn;
    void *user;
} handlers[SITES_MAX][SITE_HANDLERS];

int hos_site_find(const char *name) {
    for (unsigned i = 0; i < a64_site_count && i < SITES_MAX; i++)
        if (strcmp(a64_site_names[i], name) == 0) return (int)i;
    return -1;
}

int hos_site_attach(const char *name, hos_site_fn fn, void *user) {
    const int id = hos_site_find(name);
    if (id < 0 || !fn) return -1;
    for (int k = 0; k < SITE_HANDLERS; k++) {
        if (!handlers[id][k].fn) {
            handlers[id][k].user = user, handlers[id][k].fn = fn;   /* (user first: a call reads fn, then user) */
            hos_sites[id] = 1;
            return id;
        }
    }
    return -1;
}

/* the features' handlers, in the table's order (nx2/features.py: each site's in the order the manifests declare). A hook
   on a site this lift lacks is left out; one a full site refuses is said. */
static void __attribute__((constructor)) attach_features(void) {
    for (const hos_feature_hook *h = hos_feature_hooks; h->site; h++)
        if (hos_site_find(h->site) >= 0 && hos_site_attach(h->site, h->fn, 0) < 0)
            fprintf(stderr, "hook sites: %s: no room for the handler of %s\n", h->site, h->feature);
}

/* Every handler of an "after" site runs (their results are not looked at); at an "entry" site they run until one says
   it did the function's work */
int hos_site_call(Ctx *A64_NOESC c, unsigned id) {
    if (id >= a64_site_count || id >= SITES_MAX) return 0;
    const int entry = a64_site_entry[id];
    for (int k = 0; k < SITE_HANDLERS && handlers[id][k].fn; k++)
        if (handlers[id][k].fn(c, handlers[id][k].user) && entry) return 1;
    return 0;
}
