/* Native Hello: the example of a native source mod (docs/modding/native.md). The player's build compiles this file with
   the game's compiler into a library of the mod's own; the game calls its entry once at the start, before any script.

   It logs when it loads, counts the game's frames, counts the visits of one named hook site (actors.update: each actor's
   update, reached on the game's worker threads, so the count is atomic), says both every 600 frames, and exports add(a, b)
   to its script (main.js). */
#include "longshot_native.h"

#include <stdint.h>

static const LsnApi *api;
static LsnMod *self;
static int64_t frames;
static uint64_t updates;   /* (__atomic: the site is reached on several threads at once) */

static void on_frame(void *user, const LsnFrame *f) {
    (void)user, (void)f;
    if (++frames % 600 == 0)
        api->log(self, LSN_LOG_INFO, "%lld frames, %llu actor updates", (long long)frames,
                 (unsigned long long)__atomic_load_n(&updates, __ATOMIC_RELAXED));
}

static void on_actor_update(void *user, LsnSite *site) {
    (void)user, (void)site;   /* (api->site_reg(site, LSN_REG_X(0)) is the actor) */
    __atomic_add_fetch(&updates, 1, __ATOMIC_RELAXED);
}

/* add(a, b): two numbers, their sum */
static LsnStatus add(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user;
    if (nargs != 2 || args[0].type != LSN_NUMBER || args[1].type != LSN_NUMBER) {
        static const char why[] = "add(a, b) takes two numbers";
        result->type = LSN_STRING, result->len = sizeof why - 1, result->u.s = why;
        return LSN_E_FAILED;
    }
    result->type = LSN_NUMBER, result->u.n = args[0].u.n + args[1].u.n;
    return LSN_OK;
}

static void on_shutdown(void *user) {
    (void)user;
    api->log(self, LSN_LOG_INFO, "goodbye after %lld frames", (long long)frames);
}

LSN_MOD_MAIN(table, mod) {
    api = table, self = mod;
    api->log(self, LSN_LOG_INFO, "hello from native code (%s)", api->mod_id(self));
    if (api->on_frame(self, on_frame, NULL) != LSN_OK || api->export_fn(self, "add", add, NULL) != LSN_OK ||
        api->on_shutdown(self, on_shutdown, NULL) != LSN_OK)
        return LSN_E_FAILED;
    if (api->listen_site(self, "actors.update", on_actor_update, NULL) != LSN_OK)   /* (a game build without the site) */
        api->log(self, LSN_LOG_WARN, "no actors.update site in this game: no actor updates counted");
    return LSN_OK;
}
