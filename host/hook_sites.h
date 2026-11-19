/* (longshot) Hook sites: places in the game's code where the host steps in, each named by a file of nx2/sites/ and compiled
   into the lifted code by nx2/hooks.py (the Modding API Spec, section 8). The engine's own features attach to them (features/:
   a folder each); mods will, later, through the same table.

   A handler gets the guest's context at the site and returns 0, or, at an "entry" site, nonzero when it has done the
   function's work (the function returns at once). An "after" site runs all its handlers, in order, and does not look at
   what they return; an entry site runs them until one returns nonzero.

   What a handler may rely on: the guest's general registers (c->x[], the stack pointer), its vector registers and FPCR as
   the game has them there. Not the flags (c->n, z, c, v): the lift drops flag stores no later instruction reads. It must
   not keep c past its return (hos_site_call's context is A64_NOESC, as every call the lifted code makes: a64-kit's a64.h).
   An entry site runs when its function is called, not when the function branches back to its own start.

   A feature's handlers are attached from hos_feature_hooks, which the build writes from the features' manifests
   (nx2/features.py: features/<name>/feature.toml), in the order they declare, when the program starts and before any game
   code runs. hos_site_attach is for that time only: a handler attached while game threads run could be seen half
   written. A site the game build lacks is not attached, and its feature does nothing there (said once at start). */
#pragma once
#include "hos.h"

#ifndef A64_NOESC
#define A64_NOESC
#endif

typedef int (*hos_site_fn)(Ctx *c, void *user);

typedef struct {
    const char *site, *feature;
    hos_site_fn fn;
} hos_feature_hook;

extern const hos_feature_hook hos_feature_hooks[];   /* (nx2/features.py's, the build's features.c; ends with {0}) */

int hos_site_find(const char *name);   /* the site's number in this lift, or -1 */
int hos_site_attach(const char *name, hos_site_fn fn, void *user);   /* its number, or -1 (no such site, or too many handlers) */
int hos_site_call(Ctx *A64_NOESC c, unsigned id);   /* (the lifted code's: nx2/hooks.py) */
