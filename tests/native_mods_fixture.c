/* A native mod for tests/test_native_mods.py, built the way the build builds one (nx2/native_mods.py): functions that
   return what the loader must refuse, the storage calls (LSN 1.1) for the driver to make, and, with FIXTURE_NEWER, an entry
   built for the next major version of the table; with FIXTURE_ANSWER, one that answers that version (a minor before this
   header's, or after). */
#include "longshot_native.h"

#include <string.h>

#if defined(FIXTURE_ANSWER)

LSN_EXPORT int lsn_mod_main(const LsnApi *api, LsnMod *self) {
    if (!api) return FIXTURE_ANSWER;
    api->log(self, LSN_LOG_INFO, "the %d.%d fixture's entry ran", FIXTURE_ANSWER >> 16, FIXTURE_ANSWER & 0xffff);
    return LSN_OK;
}

#elif defined(FIXTURE_NEWER)

/* (by hand, not LSN_MOD_MAIN: a header of the next major would answer this) */
LSN_EXPORT int lsn_mod_main(const LsnApi *api, LsnMod *self) {
    if (!api) return (LSN_API_VERSION_MAJOR + 1) << 16;
    api->log(self, LSN_LOG_ERROR, "the newer fixture's entry ran");
    return LSN_OK;
}

#else

static const LsnApi *api;
static LsnMod *self;

/* (not static, as a vendored library's functions are: -fvisibility=hidden keeps it out of the library's exports) */
int fixture_calls;
int fixture_count(void) { return ++fixture_calls; }

/* Its arguments back, as an array: every kind of value both ways */
static LsnStatus echo(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user;
    fixture_count();
    result->type = LSN_ARRAY, result->len = nargs, result->u.items = args;
    return LSN_OK;
}

static LsnStatus bad_utf8(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user, (void)args, (void)nargs;
    static const char s[] = "\xff\xfe";
    result->type = LSN_STRING, result->len = 2, result->u.s = s;
    return LSN_OK;
}

/* Arrays nine deep, one past LSN_VALUE_DEPTH */
static LsnStatus deep(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user, (void)args, (void)nargs;
    static LsnValue level[9];
    for (int i = 0; i < 9; i++) {
        level[i].type = LSN_ARRAY;
        level[i].len = i < 8 ? 1 : 0;
        level[i].u.items = i < 8 ? &level[i + 1] : 0;
    }
    *result = level[0];
    return LSN_OK;
}

/* A registration after the entry returned: its status, as a number */
static void noop(void *user, const LsnFrame *f) { (void)user, (void)f; }
static LsnStatus late(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user, (void)args, (void)nargs;
    result->type = LSN_NUMBER, result->u.n = (double)api->on_frame(self, noop, 0);
    return LSN_OK;
}

static LsnStatus not_finite(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user, (void)args, (void)nargs;
    volatile double zero = 0;
    result->type = LSN_NUMBER, result->u.n = 1.0 / zero;
    return LSN_OK;
}

/* (1.1) store(scope, key, json | null): storage_set's status, as a number */
static LsnStatus store(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user;
    if (nargs != 3 || args[0].type != LSN_NUMBER || args[1].type != LSN_STRING) return LSN_E_FAILED;
    result->type = LSN_NUMBER;
    result->u.n = api->storage_set(self, (int)args[0].u.n, args[1].u.s, args[2].type == LSN_STRING ? args[2].u.s : 0);
    return LSN_OK;
}

/* (1.1) load(scope, key, cap): [storage_get's status, the text or null, the bytes it said it needs] */
static LsnStatus load(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user;
    static char buf[256];
    static LsnValue out[3];
    if (nargs != 3 || args[0].type != LSN_NUMBER || args[1].type != LSN_STRING || args[2].type != LSN_NUMBER) return LSN_E_FAILED;
    size_t need = 0, cap = (size_t)args[2].u.n;
    if (cap > sizeof buf) cap = sizeof buf;
    const LsnStatus st = api->storage_get(self, (int)args[0].u.n, args[1].u.s, buf, cap, &need);
    out[0].type = LSN_NUMBER, out[0].u.n = st;
    out[1].type = st == LSN_OK ? LSN_STRING : LSN_NULL, out[1].u.s = buf;
    out[1].len = 0;
    while (st == LSN_OK && buf[out[1].len]) out[1].len++;
    out[2].type = LSN_NUMBER, out[2].u.n = (double)need;
    result->type = LSN_ARRAY, result->len = 3, result->u.items = out;
    return LSN_OK;
}

/* (1.2) who(): [the caller's id, its own id] */
static LsnStatus who(void *user, const LsnValue *args, uint32_t nargs, LsnValue *result) {
    (void)user, (void)args, (void)nargs;
    static LsnValue out[2];
    const char *c = api->call_caller(self), *me = api->mod_id(self);
    out[0].type = c ? LSN_STRING : LSN_NULL, out[0].u.s = c ? c : "", out[0].len = c ? (uint32_t)strlen(c) : 0;
    out[1].type = LSN_STRING, out[1].u.s = me, out[1].len = (uint32_t)strlen(me);
    result->type = LSN_ARRAY, result->len = 2, result->u.items = out;
    return LSN_OK;
}

LSN_MOD_MAIN(table, mod) {
    api = table, self = mod;
    if (api->export_fn(self, "echo", echo, 0) || api->export_fn(self, "badUtf8", bad_utf8, 0) ||
        api->export_fn(self, "deep", deep, 0) || api->export_fn(self, "late", late, 0) ||
        api->export_fn(self, "notFinite", not_finite, 0) || !LSN_HAS(api, storage_get) ||
        api->export_fn(self, "store", store, 0) || api->export_fn(self, "load", load, 0) || !LSN_HAS(api, call_caller) ||
        api->export_fn(self, "who", who, 0))
        return LSN_E_FAILED;
    if (api->export_fn(self, "echo", echo, 0) != LSN_E_TAKEN || api->export_fn(self, "bad name", echo, 0) != LSN_E_ARGUMENT)
        return LSN_E_FAILED;
    return LSN_OK;
}

#endif
