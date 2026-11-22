/* Native source mods' loader and registry (Modding API spec 8.6; host/modapi/native/longshot_native.h is the mods' side,
   assets/modding/docs/native.md the authors' guide).

   The core is what does not depend on the game: opening a mod's library (dlopen, LoadLibraryExW with a UTF-8 path made
   wide), asking its entry for the version it was built against and refusing another major, calling the entry once with the
   table, the registrations the entry makes (frame and update callbacks, shutdown callbacks, functions for the mod's
   JavaScript), calling them gated by each mod's switch and timed against the script budgets, the values between JSON text
   and LsnValue, and the guest memory calls with their range check. host/modapi/native.c is the game's half: which mods are
   built and accepted (native_mods.txt), the frame phases, the hook sites, the settings, longshot/native.

   Its time: every callback is timed. Those on the game's main thread (the entry, frame, update, the functions a script calls)
   by the thread's CPU time (modrt_cpu_ns, what the script budgets count); a site's, called inline on any thread and often,
   by the wall clock (hos_now_ns: a cheap read, where the thread's CPU clock is a system call on Linux), counted apart. Each
   frame's sums are kept (lsn_core_stats) for the mod inspector (host/modapi/inspect.c).

   Storage (LSN 1.1): storage_get and storage_set check their arguments here (the scope, the key, the JSON) and the mod's
   permission (lsn_core_allow_storage), then call the host's store (lsn_core_storage: host/modapi/native.c over
   host/modapi/storage.c, the same data as the mod's script's).

   Self-contained apart from five functions of the host's (the log, the two clocks and the memory map's hos_mem_part and
   copies), which tests/native_mods_test.c stands in for. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "native/longshot_native.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LSN_CORE_MODS 64          /* native mods at once */
#define LSN_CORE_CALLBACKS 16     /* frame, update or shutdown callbacks of one mod, each */
#define LSN_CORE_FNS 128          /* exported functions of one mod */
#define LSN_CORE_NAME 64          /* bytes of an exported function's name, with its NUL */
#define LSN_CORE_RESULT_MAX ((size_t)256 << 10)   /* bytes of a function's result as JSON (api.toml [value] bytes) */
#define LSN_CORE_CALLBACK_WARN_NS 5000000LL   /* one callback: the script budget (modrt_internal.h MODRT_CALLBACK_NS) */
#define LSN_CORE_FRAME_WARN_NS 2000000LL      /* one mod's frame (MODRT_MOD_FRAME_WARN_NS) */
#define LSN_CORE_WARN_EVERY_NS 10000000000LL
#define LSN_CORE_LOG_LINES 100    /* a second, a mod (MODRT_LOG_LINES) */

enum { LSN_POINT_FRAME = 0, LSN_POINT_UPDATE = 1 };

#define LSN_CORE_HISTORY 256     /* frames whose time is kept, for the average over a second */

/* The host's (hos.h, host/hos_mem_part.h; modrt_cpu_ns: host/modapi/runtime.c, the calling thread's CPU time); the test
   stands in for them */
void hos_log_at(int level, const char *fmt, ...);
int64_t hos_now_ns(void);
int64_t modrt_cpu_ns(void);

/* A mod's library opened and its entry asked for its version: the mod (not started), or NULL with why. id and dir are
   copied; lib is the library's path (UTF-8) */
LsnMod *lsn_core_open(const char *id, const char *dir, const char *lib, char *why, size_t cap);
/* Its entry called with the table (registrations taken while it runs): 1, or 0 with why (its registrations dropped, the mod
   never called again) */
int lsn_core_start(LsnMod *m, const LsnApi *api, char *why, size_t cap);
/* The table's members the core implements: version, size, mod_id, mod_dir, log, on_frame, on_update, on_shutdown,
   export_fn, mem_read, mem_write, storage_get, storage_set. The others are left as they are (the host's: sites, settings) */
void lsn_core_api_base(LsnApi *t);

/* The mods, in the order they were opened */
int lsn_core_count(void);
LsnMod *lsn_core_at(int i);
LsnMod *lsn_core_find(const char *id);
const char *lsn_core_id(const LsnMod *m);
/* Whether it started (its entry returned LSN_OK), and whether its switch is on (it is called): any thread */
int lsn_core_started(const LsnMod *m);
int lsn_core_enabled(const LsnMod *m);
void lsn_core_set_enabled(LsnMod *m, int on);
/* 1 while its entry runs: registrations are taken only then */
int lsn_core_registering(const LsnMod *m);

/* The frame point's callbacks (LSN_POINT_*), mods in their order, each mod's in the order it registered: main thread */
void lsn_core_tick(int point, int64_t frame, double dt);
/* Every shutdown callback, once (later calls do nothing) */
void lsn_core_shutdown(void);
/* A callback's time, measured by its caller: the warning past the budget, naming the mod. Any thread */
void lsn_core_timed(LsnMod *m, int64_t ns, const char *what);
/* A site callback's time (host/modapi/native.c, by the wall clock): counted into the frame's site time, and warned about as
   lsn_core_timed. Any thread */
void lsn_core_site_timed(LsnMod *m, int64_t ns, const char *what);

/* A mod's time, as the last frame point published it (any thread: the menu's reads it) */
typedef struct {
    int64_t frame_ns;      /* the last frame: its entry, frame, update and function callbacks on the main thread (CPU time) */
    int64_t average_ns;    /* that, averaged over the frames of the last second */
    int64_t max_ns;        /* the most in one frame since it started */
    int64_t sites_ns;      /* its site callbacks in the last frame, on every thread together (wall clock) */
    uint32_t site_calls;   /* how many site callbacks that was */
    int64_t total_ns;      /* all of it since it started, main thread and sites */
    int64_t frames;        /* frames measured */
} LsnCoreStats;
/* 1 with m's stats (its first frame not over yet: zeros), 0 for no mod */
int lsn_core_stats(const LsnMod *m, LsnCoreStats *out);

/* (1.1) The host's storage, called by storage_get and storage_set once the core checked their arguments (scope 0 to 2, a key
   of 1 to LSN_STORAGE_KEY_MAX bytes of UTF-8, json a JSON value's text or NULL to take the key out) and the mod's
   permission. get: LSN_OK with the value's text in *json (malloc'd, NUL-terminated), LSN_E_UNKNOWN for none, LSN_E_NEWER.
   set: LSN_OK, LSN_E_LIMIT (a quota or the key count; nothing changed), LSN_E_NEWER. Any thread */
typedef struct {
    LsnStatus (*get)(const char *mod_id, int scope, const char *key, char **json);
    LsnStatus (*set)(const char *mod_id, int scope, const char *key, const char *json);
} LsnCoreStorage;
void lsn_core_storage(const LsnCoreStorage *store);
/* Whether the mod's manifest asks for storage (the host says, before its entry): without, storage_* answer LSN_E_DENIED */
void lsn_core_allow_storage(LsnMod *m, int on);

/* A function of mod_id's called with args_json (a JSON array of null, booleans, numbers, strings and arrays of them):
   LSN_OK with *result_json (malloc'd, NUL-terminated) and its length; LSN_E_UNKNOWN (no such mod, or function, or the mod
   is off), LSN_E_ARGUMENT (the arguments are not such an array), LSN_E_LIMIT (its result is too large), LSN_E_FAILED (it
   said so, or its result is not a value): why says what. caller is the calling script mod's id, which the function reads
   with call_caller (LSN 1.2) while it runs. Main thread */
LsnStatus lsn_core_call(const char *mod_id, const char *name, const char *args_json, size_t args_len, char **result_json,
                        size_t *result_len, char *why, size_t cap, const char *caller);

/* A value as JSON text into a buffer the core grows: 1, or 0 with why (not a value: a type out of range, a number not
   finite, a string not UTF-8 or with a NUL, too deep or too many items, past limit bytes) */
int lsn_value_json(const LsnValue *v, char **out, size_t *len, size_t limit, char *why, size_t cap);

/* The range check of mem_read and mem_write: LSN_OK when [addr, addr + len) is not empty, does not wrap, and lies wholly in
   one part of the game's memory that may be read (write: written); LSN_E_RANGE else */
LsnStatus lsn_core_mem_check(uint64_t addr, uint64_t len, int write);

#ifdef __cplusplus
}
#endif
