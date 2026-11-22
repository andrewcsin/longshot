/* (longshot) The switches that change during a run (gpu/vk/switches_live.def): set marks a value, apply makes it the one the
   game reads.

   A switch is read as it always was, through its own rule and default, into a value its reader keeps; what changes is where
   the text comes from and when the kept value is worked out again. hos_sw_env(name) is the switch's text as the game reads it
   now: the environment's (and longshot_env.txt's) until an apply gives it another. hos_sw_generation() counts the applies; a
   reader keeps the generation its value was worked out at, and works it out again when it has moved:

       static int v;
       static unsigned seen;
       unsigned g;
       if ((g = hos_sw_due(&seen))) {   (0: the kept value is the current one)
           v = hos_sw_on("HOS_NO_HANDOFF") ? 0 : 1;
           hos_sw_seen(&seen, g);
       }

   so a use costs two loads, and a value is never kept for a generation it was not worked out at: an apply that lands while a
   reader works leaves seen behind, and the next use works it out again. A thread may use the old value for the call in flight,
   and each thread takes the new one at its next use: the switches listed are those whose value is decided again at each use,
   so nothing the old value made needs remaking.

   The doors: hos_sw_set (pending until an apply: the control bridge's switch_set), hos_sw_apply (switch_apply, HOS_AB's
   sides), hos_sw_each (switch_list). A name that is no switch, or a switch read once at the start, is refused with why. The
   texts are kept for the run (never freed): a reader may hold one while an apply gives the switch another. */
#pragma once

#include <stddef.h>
#include "../gpu/vk/compat/longshot_env.h"

#ifdef __cplusplus
extern "C" {
#endif

extern unsigned hos_sw_gen;   /* (applies that changed a value, from 1) */
static inline unsigned hos_sw_generation(void) { return __atomic_load_n(&hos_sw_gen, __ATOMIC_ACQUIRE); }
/* the generation to work a kept value out at, when it is not the one the value was worked out at; 0 when it is */
static inline unsigned hos_sw_due(const unsigned *seen) {
    const unsigned g = hos_sw_generation();
    return __atomic_load_n(seen, __ATOMIC_ACQUIRE) == g ? 0 : g;
}
static inline void hos_sw_seen(unsigned *seen, unsigned g) { __atomic_store_n(seen, g, __ATOMIC_RELEASE); }

/* (hos_main.c, before the game's threads, after longshot_env.txt: every switch's text taken from the environment, so no
   read takes the store's lock; a read before it takes the text itself, under the lock) */
void hos_sw_init(void);
/* the text the game reads now for a switch of switches_live.def; NULL: unset. (Another name: the environment's, as getenv) */
const char *hos_sw_env(const char *name);
/* the switches' rules (longshot_env.h) on that text */
static inline int hos_sw_on(const char *name) {
    const char *v = hos_sw_env(name);
    return v && !env_value_off(v);
}
static inline int hos_sw_on_or(const char *name, int def) {
    const char *v = hos_sw_env(name);
    return v ? !env_value_off(v) : def != 0;
}
static inline int hos_sw_int(const char *name, int def) {
    const char *v = hos_sw_env(name);
    char *end;
    long n;
    if (!v || !*v) return def;
    n = strtol(v, &end, 0);
    return end == v ? def : (int)n;
}

enum { HOS_SW_OK = 0, HOS_SW_UNKNOWN = -1, HOS_SW_AT_START = -2, HOS_SW_BAD_VALUE = -3 };
/* name's value for the next apply (value NULL: unset). HOS_SW_OK, or why not: no switch of this build, a switch read once at
   the start, or a value its type does not take (an int's or a float's must be a number); why: a line saying so */
int hos_sw_set(const char *name, const char *value, char *why, size_t cap);
int hos_sw_live(const char *name);   /* 1: name changes at an apply */
int hos_sw_pending(void);            /* how many switches have a value set for the next apply */
/* the pending values made the game's: each reader takes its switch's at its next use. names: those whose text changed, "NAME=
   value" (or NAME unset), ", " between; how many. The generation moves when one did */
int hos_sw_apply(char *names, size_t cap);
/* the i-th row of switches.def: 1, its name, type ("bool", "int"...) and kind, whether it changes at an apply, the text the
   game reads now (a switch read once: the environment's) and, for one with a value set for the next apply, that value
   (*pending_set 1; *pending NULL: unset); 0 past the end */
int hos_sw_each(int i, const char **name, const char **type, const char **kind, int *live, const char **now,
                const char **pending, int *pending_set);

#ifdef __cplusplus
}
#endif
