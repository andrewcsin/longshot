/* longshot_native.h: the stable C interface of a native source mod (Modding API spec 8.6; assets/modding/docs/native.md).

   A native source mod ships C or C++ sources in its native/ folder; the player's build compiles them, with the game's own
   compiler and flags for the player's PC, into a shared library of the mod's own beside the game (nx2/native_mods.py). This
   header is the only one the build puts on the include path: a mod includes it, the C library's and the C++ library's own
   headers, and its own (vendored code inside native/ is fine). Nothing else of Longshot is reachable: no symbol of the game
   is exported to a mod, so everything a mod calls is in the table below, which the game hands to the mod's entry.

   This is the unsafe tier's strongest step. A native mod's code runs as the player, with everything the player can do on
   their PC: their files, their network, other programs. Longshot cannot check, limit or stop it. The Mods tab says so and
   asks before it is built; only a mod whose sources the player trusts is safe.

   The entry. A mod defines it with LSN_MOD_MAIN, which is the one symbol its library exports (the build compiles with
   -fvisibility=hidden):

       #include "longshot_native.h"

       LSN_MOD_MAIN(api, self) {
           api->log(self, LSN_LOG_INFO, "hello from %s", api->mod_id(self));
           return LSN_OK;
       }

   The game first calls the entry with two NULLs, and LSN_MOD_MAIN answers with the LSN_API_VERSION the mod was built
   against: a mod of another major version is refused before any of its code runs. Then it calls it once with the table and
   the mod's handle, on the game's main thread, before any mod's script starts. LSN_MOD_MAIN checks the table's version and
   size itself and returns LSN_E_VERSION when the game's table is older than the header the mod was built with.

   Rules of the table:
     - Every registration (on_frame, on_update, on_shutdown, export_fn, listen_site, listen_own_site) is made inside the
       entry; after it returns they are refused with LSN_E_STATE. A mod's callbacks are never unloaded: a mod turned off in
       the game stops being called, and a mod turned on again is called again.
     - Frame, update and exported functions are called on the game's main thread, at the frame points script mods get
       (spec 7.4: frame, then update, each right after the scripts'), one at a time. Shutdown callbacks are called once, on
       the thread that ends the game normally (the process's exit); a crash calls none.
     - A site callback is called inline, on whatever thread reached the site, while the game's code waits: it must be quick
       and thread-safe. Only at a serial site, reached on the game's main thread, may it change the site's arguments or give
       the site's answer (site_writable says when); everywhere else they are read-only, the rule of
       docs/dev/reference/hooks.md#who-may-change-the-outcome. At a named site, also only as the site's one answerer: the
       listeners are called after Longshot's own callback and the game services', in the mods' load order, and the first
       that may answer does (Longshot's own callback where the site has one); the others read, and the clash is in the log
       and the Mods tab. A replace site is read-only to a listener.
     - Nothing can preempt native code. The game measures each callback and warns in the log, naming the mod, when one runs
       past the script budgets (5 ms a callback, 2 ms a frame).
     - Strings are UTF-8 and NUL-terminated. A pointer the game hands a callback is valid until that callback returns.

   Versioning: LSN_API_VERSION is major << 16 | minor. A minor release only appends members to LsnApi (size grows), never
   moves or changes one; a new major is a new table. The game loads a mod built for its major and for its minor or an older
   one (a 1.0 mod runs on a 1.1 game: the members it knows are where they were), and refuses one built for a newer minor
   before its entry sees the table. LSN_HAS(api, member) says whether the game's table has a member.

     1.0  the first table: who and where, the log, frame points, functions for JavaScript, hook sites, guest memory, settings
     1.1  storage_get, storage_set: the mod's storage (longshot/storage's three scopes, the same data as its script's);
          and listen_site's named sites as they are now: several listeners a site, called after the engine's own callback
          and the game services' (in 1.0, before the engine's, read-only), the site's one answerer able to write at a
          serial site (site_writable), and site_nargs, site_arg and site_set_arg given a named site's table args (in 1.0,
          an own site's alone). No game with the 1.0 table shipped, so 1.1 holds both changes
     1.2  call_caller: the script mod whose longshot/native call is running (an exported function is told who called it).
          A script calls a function of another mod's native code only when it holds the permission native itself */
#ifndef LONGSHOT_NATIVE_H
#define LONGSHOT_NATIVE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LSN_API_VERSION_MAJOR 1
#define LSN_API_VERSION_MINOR 2
#define LSN_API_VERSION ((LSN_API_VERSION_MAJOR << 16) | LSN_API_VERSION_MINOR)

#if defined(_WIN32)
#define LSN_EXPORT __declspec(dllexport)
#else
#define LSN_EXPORT __attribute__((visibility("default")))
#endif

#if defined(__GNUC__) || defined(__clang__)
#define LSN_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define LSN_PRINTF(f, a)
#endif

/* What a call of the table answers (0 is success) */
typedef enum {
    LSN_OK = 0,
    LSN_E_ARGUMENT = -1,    /* an argument is not one the call takes (NULL, empty, too long, not UTF-8) */
    LSN_E_RANGE = -2,       /* guest memory: the range is not wholly inside one part the mod may read (or write) */
    LSN_E_UNKNOWN = -3,     /* no such site, function or setting */
    LSN_E_LIMIT = -4,       /* past a limit (registrations, size of a value) */
    LSN_E_STATE = -5,       /* not now: a registration after the entry returned, a write at a read-only site */
    LSN_E_TAKEN = -6,       /* a name or a site that has its one owner already */
    LSN_E_VERSION = -7,     /* (the entry's answer) the game's table is older than the header the mod was built with */
    LSN_E_FAILED = -8,      /* (an exported function's answer) it failed; its result's string is the message */
    LSN_E_DENIED = -9,      /* (1.1) the mod's manifest does not ask for the permission the call needs (storage) */
    LSN_E_NEWER = -10       /* (1.1) storage: the scope's data was written by a newer version of the mod; it is kept as it is */
} LsnStatus;

/* (1.1) The storage scopes (longshot/storage, spec 9.5 and 9.6): this PC's, the player's profile's, the playthrough's */
enum { LSN_STORAGE_GLOBAL = 0, LSN_STORAGE_PROFILE = 1, LSN_STORAGE_SAVE = 2 };
#define LSN_STORAGE_KEY_MAX 256   /* bytes of a key */
#define LSN_STORAGE_VALUE_MAX (1u << 20)   /* bytes of a value's JSON text, set through the table */

enum { LSN_LOG_ERROR = 0, LSN_LOG_WARN = 1, LSN_LOG_INFO = 2, LSN_LOG_DEBUG = 3 };

/* The mod, as the game knows it: the second argument of the entry, passed back to every call */
typedef struct LsnMod LsnMod;
/* One visit of a site, valid while its callback runs */
typedef struct LsnSite LsnSite;

/* A value between a mod's JavaScript and its native code (longshot/native): null, a boolean, a number (a double, as in
   JavaScript), a UTF-8 string or an array of values (at most LSN_VALUE_DEPTH deep). Strings and arrays the game hands a
   function are valid until it returns; a function's result may point into the mod's own memory, which the game copies
   before anything else of the mod runs */
typedef enum { LSN_NULL = 0, LSN_BOOL = 1, LSN_NUMBER = 2, LSN_STRING = 3, LSN_ARRAY = 4 } LsnType;
typedef struct LsnValue {
    int32_t type;            /* LsnType */
    uint32_t len;            /* a string's bytes (without its NUL), an array's items */
    union {
        int32_t b;
        double n;
        const char *s;       /* NUL-terminated */
        const struct LsnValue *items;
    } u;
} LsnValue;
#define LSN_VALUE_DEPTH 8
#define LSN_ARGS_MAX 16          /* arguments of one call */
#define LSN_STRING_MAX (1u << 20) /* bytes of one string, either way */
#define LSN_ITEMS_MAX 65536      /* items of one value, all its arrays together */

/* One frame, as script mods get it (longshot/game frame): the game frame's number and the seconds since the last */
typedef struct {
    int64_t frame;
    double dt;
} LsnFrame;

typedef void (*LsnFrameFn)(void *user, const LsnFrame *frame);
typedef void (*LsnShutdownFn)(void *user);
/* A function the mod's JavaScript calls (longshot/native call): its arguments, and *result to fill (LSN_NULL when left).
   LSN_OK, or LSN_E_FAILED with *result a string saying why (the script gets an error with that message) */
typedef LsnStatus (*LsnFn)(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result);
/* A site reached */
typedef void (*LsnSiteFn)(void *user, LsnSite *site);

/* A register of the guest's at a site: x0..x30, sp, and the low 64 bits of v0..v31 (s and d registers) */
#define LSN_REG_X(n) (n)
#define LSN_REG_SP 31
#define LSN_REG_V(n) (32 + (n))

typedef struct LsnApi {
    uint32_t version;        /* the game's LSN_API_VERSION */
    uint32_t size;           /* sizeof(LsnApi) in the game: members past it are not there */

    /* ---- who and where ---- */
    const char *(*mod_id)(LsnMod *self);       /* the manifest's id, "owner/name" */
    const char *(*mod_dir)(LsnMod *self);      /* the mod's folder (UTF-8): its own files, read-only by agreement */

    /* ---- the log: the game's log, the line tagged with the mod's id, as a script mod's longshot/log is ---- */
    void (*log)(LsnMod *self, int level, const char *fmt, ...) LSN_PRINTF(3, 4);

    /* ---- frame points (main thread) ---- */
    LsnStatus (*on_frame)(LsnMod *self, LsnFrameFn fn, void *user);     /* each game frame, with longshot/game frame */
    LsnStatus (*on_update)(LsnMod *self, LsnFrameFn fn, void *user);    /* each frame, with longshot/game update */
    LsnStatus (*on_shutdown)(LsnMod *self, LsnShutdownFn fn, void *user); /* once, at the game's normal exit */

    /* ---- functions for JavaScript: name is 1 to 63 of [A-Za-z0-9_.]; one function a name a mod ---- */
    LsnStatus (*export_fn)(LsnMod *self, const char *name, LsnFn fn, void *user);

    /* ---- hook sites ----
       listen_site: a named site of the game's site table (host/game/sites/<build>/sites.toml, docs/dev/reference/hooks.md), told
       each time the game reaches it, after the engine's own callback there and the game services', in the mods' load
       order. Read-only, except as the site's answerer at a serial site (above).
       listen_own_site: a site of the mod's own sites.toml (spec 8.3), built into the game: LSN_E_UNKNOWN when the game was
       not built with it. One listener an own site, a script's or native code's; a named site takes several */
    LsnStatus (*listen_site)(LsnMod *self, const char *name, LsnSiteFn fn, void *user);
    LsnStatus (*listen_own_site)(LsnMod *self, const char *name, LsnSiteFn fn, void *user);
    const char *(*site_name)(const LsnSite *site);
    uint64_t (*site_reg)(const LsnSite *site, int reg);          /* LSN_REG_*; 0 out of range */
    /* A site's argument i (its table's args, in order: the mod's sites.toml for an own site, the game's for a named one),
       as its type reads from the register (a float's bits in the low 32); how many it has */
    int (*site_nargs)(const LsnSite *site);
    uint64_t (*site_arg)(const LsnSite *site, int i);
    /* 1 when this visit may change the outcome: a serial site reached on the game's main thread (a named one: as its
       answerer, and not a replace site) */
    int (*site_writable)(const LsnSite *site);
    LsnStatus (*site_set_arg)(LsnSite *site, int i, uint64_t bits);  /* written back into its register after the callback */
    LsnStatus (*site_answer)(LsnSite *site, int answer);             /* the forms that ask: can_return, branch, allow */

    /* ---- the game's memory, by guest address: [addr, addr + len) wholly inside one part of it (the image's segments, the
       heap, a region the game mapped; spec 8.3 memory.regions), checked so that no range wraps. Writes refuse code and
       read-only data. Made at once, on the calling thread: the game's threads may be using the same bytes ---- */
    LsnStatus (*mem_read)(LsnMod *self, uint64_t addr, void *dst, uint64_t len);
    LsnStatus (*mem_write)(LsnMod *self, uint64_t addr, const void *src, uint64_t len);

    /* ---- the mod's declared settings (mod.json "settings", spec 11.5): the value now as JSON text into out (NUL-terminated).
       LSN_E_UNKNOWN for no such setting, LSN_E_LIMIT when it does not fit (*need says how many bytes would). Main thread */
    LsnStatus (*setting_json)(LsnMod *self, const char *id, char *out, size_t cap, size_t *need);

    /* ---- (1.1) the mod's storage: longshot/storage's scopes (LSN_STORAGE_*), the same data its script reads and writes, kept
       and written by the game as a script's is (the quotas, the save scope following the game's save slots). Needs the
       permission storage in mod.json (LSN_E_DENIED without). A key is 1 to LSN_STORAGE_KEY_MAX bytes of UTF-8; a value is
       JSON text, any JSON value (objects too), of at most LSN_STORAGE_VALUE_MAX bytes and LSN_ITEMS_MAX members in one array
       or object. Any thread: each call is whole on its own.
       storage_get: the key's value as JSON text into out (NUL-terminated); LSN_E_UNKNOWN when the key has none, LSN_E_LIMIT
         when it does not fit (*need says how many bytes would), LSN_E_NEWER when a newer version of the mod wrote the scope.
       storage_set: json is the key's new value (NULL or "null": the key is taken out); LSN_E_ARGUMENT for text that is not
         JSON, LSN_E_LIMIT past LSN_STORAGE_VALUE_MAX, the scope's quota or its key count (nothing is changed), LSN_E_NEWER
         as above ---- */
    LsnStatus (*storage_get)(LsnMod *self, int scope, const char *key, char *out, size_t cap, size_t *need);
    LsnStatus (*storage_set)(LsnMod *self, int scope, const char *key, const char *json);

    /* ---- (1.2) who called: inside an exported function, the id ("owner/name") of the script mod whose longshot/native
       call it is: the mod's own script, or another mod that lists it in its dependencies and was granted the permission
       native (the player trusted that mod with native code too). NULL outside a call. Valid until the function returns.
       A function that only its own script may use checks it: strcmp(api->call_caller(self), api->mod_id(self)) ---- */
    const char *(*call_caller)(LsnMod *self);
} LsnApi;

/* Whether the game's table has member (one a later minor added): LSN_HAS(api, storage_get) */
#define LSN_HAS(api, member) \
    ((api)->size >= offsetof(LsnApi, member) + sizeof(((const LsnApi *)0)->member) && (api)->member != NULL)

/* The entry: LSN_MOD_MAIN(api, self) { ... return LSN_OK; } defines the exported lsn_mod_main and checks the game's table
   before the mod's body runs */
#define LSN_ENTRY_NAME "lsn_mod_main"
#ifdef __cplusplus
#define LSN__EXTERN extern "C"
#else
#define LSN__EXTERN
#endif
#define LSN_MOD_MAIN(api, self)                                                                                          \
    static int lsn__main(const LsnApi *api, LsnMod *self);                                                               \
    LSN__EXTERN LSN_EXPORT int lsn_mod_main(const LsnApi *lsn__api, LsnMod *lsn__self) {                                 \
        if (!lsn__api) return LSN_API_VERSION;                                                                           \
        if ((lsn__api->version >> 16) != LSN_API_VERSION_MAJOR || lsn__api->size < sizeof(LsnApi)) return LSN_E_VERSION; \
        return lsn__main(lsn__api, lsn__self);                                                                           \
    }                                                                                                                    \
    static int lsn__main(const LsnApi *api, LsnMod *self)

/* (the game's) the entry's type */
typedef int (*LsnMainFn)(const LsnApi *api, LsnMod *self);

#ifdef __cplusplus
}
#endif

#endif
