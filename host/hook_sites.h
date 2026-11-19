/* (longshot) Hook sites: places in the game's code where the host steps in, named in nx2/sites/<build id>.toml and compiled
   into the lifted code by nx2/hooks.py (the Modding API Spec, section 8). The engine's own features attach to them here;
   mods will, later, through the same table.

   A handler gets the guest's context at the site and returns 0, or, at an "entry" site, nonzero when it has done the
   function's work (the function returns at once). At an "after" site its result is not looked at. Several handlers of
   one site run in the order they attached, until one returns nonzero.

   HOS_SITE("name", fn) attaches fn when the program starts, before any game code runs. A site the game build lacks (a
   version without a table, or one whose table does not name it) is not attached, and its feature does nothing. */
#pragma once
#include "hos.h"

typedef int (*hos_site_fn)(Ctx *c, void *user);

int hos_site_find(const char *name);   /* the site's number in this lift, or -1 */
int hos_site_attach(const char *name, hos_site_fn fn, void *user);   /* its number, or -1 (no such site, or too many handlers) */
int hos_site_call(Ctx *c, unsigned id);   /* (the lifted code's: nx2/hooks.py) */

#define HOS_SITE(name, fn) \
    static void __attribute__((constructor)) hos_site_attach_##fn(void) { (void)hos_site_attach(name, fn, 0); }
