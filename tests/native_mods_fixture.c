/* A native mod for tests/test_native_mods.py, built the way the build builds one (nx2/native_mods.py): functions that
   return what the loader must refuse, and, with FIXTURE_NEWER, an entry built for the next major version of the table. */
#include "longshot_native.h"

#ifdef FIXTURE_NEWER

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

LSN_MOD_MAIN(table, mod) {
    api = table, self = mod;
    if (api->export_fn(self, "echo", echo, 0) || api->export_fn(self, "badUtf8", bad_utf8, 0) ||
        api->export_fn(self, "deep", deep, 0) || api->export_fn(self, "late", late, 0) ||
        api->export_fn(self, "notFinite", not_finite, 0))
        return LSN_E_FAILED;
    if (api->export_fn(self, "echo", echo, 0) != LSN_E_TAKEN || api->export_fn(self, "bad name", echo, 0) != LSN_E_ARGUMENT)
        return LSN_E_FAILED;
    return LSN_OK;
}

#endif
