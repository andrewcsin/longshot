/* tests/test_native_mods.py's driver: host/modapi/native_core.c, the real loader, over a fake host (the log, the clock and
   a made-up guest memory map) and a fake table for the game's members (sites, settings), against libraries the build's own
   commands made (nx2/native_mods.py): assets/modding/examples/native-hello (from its folder, or from a package of it), the fixture
   (tests/native_mods_fixture.c), the fixture built for the next major version, and two that answer native API 1.0 (an
   older minor: it loads) and 1.3 (a newer one: refused). The storage calls (LSN 1.1) go to a fake store here, as the
   game's go to host/modapi/storage.c (tests/test_modstore.py checks that one).

     native_mods_test <native-hello> <fixture> <newer fixture> <1.0 fixture> <1.3 fixture>

   Prints "ok - <check>" or "FAIL - <check>: ..." a line, and exits 1 when one failed. */
#include "native_core.h"
#include "hos_mem_part.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- the fake host ---- */

static char logbuf[1 << 16];
static size_t loglen;

void hos_log_at(int level, const char *fmt, ...) {
    char line[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    const int n = snprintf(logbuf + loglen, sizeof logbuf - loglen, "%d %s\n", level, line);
    if (n > 0 && (size_t)n < sizeof logbuf - loglen) loglen += (size_t)n;
}

int64_t hos_now_ns(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

int64_t modrt_cpu_ns(void) {   /* (host/modapi/runtime.c's: the thread's CPU time) */
#ifdef _WIN32
    return hos_now_ns();
#else
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)) return hos_now_ns();
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
#endif
}

/* ---- the fake store (host/modapi/native.c over storage.c in the game): a few keys; "newer" a scope a newer version wrote,
   a value of "full" past a quota ---- */

static struct { char mod[64], key[64], json[256]; int scope, used; } kept[16];

static LsnStatus fake_get(const char *mod, int scope, const char *key, char **json) {
    if (!strcmp(key, "newer")) return LSN_E_NEWER;
    for (int i = 0; i < 16; i++)
        if (kept[i].used && kept[i].scope == scope && !strcmp(kept[i].mod, mod) && !strcmp(kept[i].key, key)) {
            *json = (char *)malloc(strlen(kept[i].json) + 1);
            strcpy(*json, kept[i].json);
            return LSN_OK;
        }
    return LSN_E_UNKNOWN;
}

static LsnStatus fake_set(const char *mod, int scope, const char *key, const char *json) {
    if (!strcmp(key, "newer")) return LSN_E_NEWER;
    if (json && !strcmp(json, "\"full\"")) return LSN_E_LIMIT;
    int at = -1;
    for (int i = 0; i < 16 && at < 0; i++)
        if (kept[i].used && kept[i].scope == scope && !strcmp(kept[i].mod, mod) && !strcmp(kept[i].key, key)) at = i;
    if (!json) {
        if (at >= 0) kept[at].used = 0;
        return LSN_OK;
    }
    for (int i = 0; i < 16 && at < 0; i++)
        if (!kept[i].used) at = i;
    if (at < 0 || strlen(json) >= sizeof kept[0].json) return LSN_E_LIMIT;
    snprintf(kept[at].mod, sizeof kept[at].mod, "%s", mod);
    snprintf(kept[at].key, sizeof kept[at].key, "%s", key);
    snprintf(kept[at].json, sizeof kept[at].json, "%s", json);
    kept[at].scope = scope, kept[at].used = 1;
    return LSN_OK;
}
static int stored(const char *key) {
    for (int i = 0; i < 16; i++)
        if (kept[i].used && !strcmp(kept[i].key, key)) return 1;
    return 0;
}

/* Guest memory: data at 0x10000, code at 0x20000, Longshot's own at 0x30000, 4 KB each. The part's check is naive on
   purpose (its end may wrap): the loader's own check is what keeps a wrapping range out */
static uint8_t data[0x1000], code[0x1000];
static const struct { uint64_t lo, hi; int kind; } parts[] = {
    {0x10000, 0x11000, HOS_MEM_PART_DATA}, {0x20000, 0x21000, HOS_MEM_PART_CODE}, {0x30000, 0x31000, HOS_MEM_PART_SYSTEM}};

int hos_mem_part(uint64_t addr, uint64_t n) {
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++)
        if (addr >= parts[i].lo && addr + n <= parts[i].hi) return parts[i].kind;
    return HOS_MEM_PART_NONE;
}
static uint8_t *at(uint64_t a) { return a >= 0x20000 ? code + (a - 0x20000) : data + (a - 0x10000); }
int hos_mem_copy_out(uint64_t a, void *dst, uint64_t n) { memcpy(dst, at(a), (size_t)n); return 1; }
int hos_mem_copy_in(uint64_t a, const void *src, uint64_t n) { memcpy(at(a), src, (size_t)n); return 1; }

/* ---- the fake table's game members ---- */

static char listened[128];
static LsnStatus fake_listen_site(LsnMod *self, const char *name, LsnSiteFn fn, void *user) {
    (void)user;
    if (!lsn_core_registering(self) || !fn) return LSN_E_STATE;
    snprintf(listened + strlen(listened), sizeof listened - strlen(listened), "%s;", name);
    return LSN_OK;
}
static LsnStatus fake_listen_own(LsnMod *self, const char *name, LsnSiteFn fn, void *user) {
    (void)self, (void)name, (void)fn, (void)user;
    return LSN_E_UNKNOWN;
}

/* ---- checks ---- */

static int failed;
static void check(int ok, const char *what, const char *detail) {
    if (ok) printf("ok - %s\n", what);
    else printf("FAIL - %s: %s\n", what, detail ? detail : ""), failed = 1;
}
static int logged(const char *text) { return strstr(logbuf, text) != NULL; }
static int count(const char *text) {
    int n = 0;
    for (const char *p = logbuf; (p = strstr(p, text)) != NULL; p++) n++;
    return n;
}

static LsnStatus call(const char *mod, const char *fn, const char *args, char *out, size_t cap, char *why, size_t why_cap) {
    char *res = NULL;
    size_t len = 0;
    const LsnStatus st = lsn_core_call(mod, fn, args, strlen(args), &res, &len, why, why_cap, "local/caller");
    snprintf(out, cap, "%s", res ? res : "");
    free(res);
    return st;
}

int main(int argc, char **argv) {
    if (argc != 6) {
        fprintf(stderr, "usage: native_mods_test <native-hello> <fixture> <newer fixture> <1.0 fixture> <1.3 fixture>\n");
        return 2;
    }
    LsnApi table;
    memset(&table, 0, sizeof table);
    lsn_core_api_base(&table);
    table.listen_site = fake_listen_site;
    table.listen_own_site = fake_listen_own;
    static const LsnCoreStorage fake_store = {fake_get, fake_set};
    lsn_core_storage(&fake_store);
    char why[512], out[512];

    /* the table's version: 1.2, its size the whole table's; LSN_HAS over an older game's table */
    check(table.version == (1u << 16 | 2u) && table.size == sizeof(LsnApi), "the table is native API 1.2, whole", NULL);
    LsnApi old = table;
    old.size = (uint32_t)offsetof(LsnApi, storage_get);
    check(LSN_HAS(&table, storage_get) && LSN_HAS(&table, storage_set) && !LSN_HAS(&old, storage_get) &&
          LSN_HAS(&old, log) && LSN_HAS(&old, mem_write), "LSN_HAS: a 1.0 table has no storage members", NULL);

    /* the version: a library built for the next major is refused before its entry sees the table */
    LsnMod *newer = lsn_core_open("local/newer", "", argv[3], why, sizeof why);
    check(!newer && strstr(why, "built for native API 2.0"), "a mod built for a newer major version is refused", why);
    check(!logged("the newer fixture's entry ran"), "the refused mod's entry never got the table", logbuf);
    check(!lsn_core_find("local/newer"), "a refused mod is not kept", NULL);
    LsnMod *minor_new = lsn_core_open("local/v13", "", argv[5], why, sizeof why);
    check(!minor_new && strstr(why, "built for native API 1.3") && strstr(why, "needs a newer Longshot"),
          "a mod built for a newer minor (1.3) is refused before its entry sees the table", why);
    LsnMod *minor_old = lsn_core_open("local/v10", "", argv[4], why, sizeof why);
    check(minor_old && lsn_core_start(minor_old, &table, why, sizeof why) && logged("the 1.0 fixture's entry ran"),
          "a mod built for an older minor (1.0) loads and starts on 1.2", why);

    /* the example: its entry, its frames, its switch */
    LsnMod *hello = lsn_core_open("local/native-hello", "/mods/native-hello", argv[1], why, sizeof why);
    check(hello != NULL, "native-hello's library opens", why);
    if (!hello) return 1;
    check(lsn_core_start(hello, &table, why, sizeof why), "native-hello's entry returns LSN_OK", why);
    check(logged("2 mod runtime: local/native-hello: hello from native code (local/native-hello)"),
          "its entry logs into the mods' log, tagged with its id, at info", logbuf);
    check(!strcmp(listened, "actors.update;"), "it listens to the named site actors.update", listened);
    check(!lsn_core_registering(hello), "registrations end with the entry", NULL);
    for (int i = 0; i < 600; i++) lsn_core_tick(LSN_POINT_FRAME, i, 1.0 / 60);
    check(logged("600 frames, 0 actor updates"), "its frame callback is called each frame", logbuf);
    lsn_core_set_enabled(hello, 0);
    for (int i = 0; i < 1200; i++) lsn_core_tick(LSN_POINT_FRAME, 600 + i, 1.0 / 60);
    check(!logged("1200 frames"), "a mod turned off is not called", logbuf);
    LsnStatus st = call("local/native-hello", "add", "[2,3]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_UNKNOWN && strstr(why, "turned off"), "a mod turned off answers no call", why);
    lsn_core_set_enabled(hello, 1);
    for (int i = 0; i < 600; i++) lsn_core_tick(LSN_POINT_FRAME, 1800 + i, 1.0 / 60);
    check(logged("1200 frames, 0 actor updates") && count("frames, 0 actor updates") == 2,
          "turned on again, it is called again (its count went on from where it stopped)", logbuf);

    /* its time: published at each frame point, for the mod inspector */
    LsnCoreStats ts;
    check(lsn_core_stats(hello, &ts) && ts.frames == 2400 && ts.max_ns >= ts.frame_ns && ts.total_ns >= ts.max_ns,
          "its time is published at each frame point (2400 frames, the most, the total)", NULL);
    lsn_core_site_timed(hello, 1000, "a site"), lsn_core_site_timed(hello, 2500, "a site"), lsn_core_site_timed(hello, 500, "a site");
    lsn_core_stats(hello, &ts);
    check(ts.sites_ns == 0 && ts.site_calls == 0, "a site's time waits for the frame's end", NULL);
    lsn_core_tick(LSN_POINT_FRAME, 2400, 1.0 / 60);
    lsn_core_stats(hello, &ts);
    check(ts.sites_ns == 4000 && ts.site_calls == 3, "the frame's site time and calls, every thread's together", NULL);
    lsn_core_tick(LSN_POINT_FRAME, 2401, 1.0 / 60);
    lsn_core_stats(hello, &ts);
    check(ts.sites_ns == 0 && ts.site_calls == 0 && ts.frames == 2402, "and the next frame's own (none)", NULL);
    check(!lsn_core_stats(NULL, &ts), "no stats for no mod", NULL);

    /* the script's calls: JSON text to values and back */
    st = call("local/native-hello", "add", "[2,3]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "5"), "add(2, 3) is 5", why);
    st = call("local/native-hello", "add", "[0.25,-1e300]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-1.0000000000000001e+300"), "numbers cross as doubles", out);
    st = call("local/native-hello", "add", "[\"a\",1]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_FAILED && strstr(why, "add(a, b) takes two numbers"), "a function's failure carries its message", why);
    st = call("local/native-hello", "sub", "[1,2]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_UNKNOWN && strstr(why, "exports no native function \"sub\""), "an unknown function is named", why);
    st = call("local/native-hello", "add", "{\"a\":1}", out, sizeof out, why, sizeof why);
    check(st == LSN_E_ARGUMENT, "the arguments are an array", why);
    st = call("local/native-hello", "add", "[{\"a\":1},2]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_ARGUMENT && strstr(why, "an object"), "an object does not cross", why);
    st = call("local/native-hello", "add", "[1,", out, sizeof out, why, sizeof why);
    check(st == LSN_E_ARGUMENT && strstr(why, "not JSON"), "arguments that are not JSON are refused", why);
    st = call("local/nobody", "add", "[1,2]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_UNKNOWN, "a mod that is not loaded answers no call", why);

    LsnMod *fx = lsn_core_open("local/fixture", "", argv[2], why, sizeof why);
    check(fx && lsn_core_start(fx, &table, why, sizeof why), "the fixture starts (a name taken twice and a bad name refused)",
          why);
    st = call("local/fixture", "echo", "[1.5,\"a\\\"b\\n\\u00e9\",true,false,null,[[],[2]]]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "[1.5,\"a\\\"b\\u000a\xc3\xa9\",true,false,null,[[],[2]]]"),
          "every kind of value crosses both ways", out);
    /* (1.2) the function is told who called, during the call only */
    st = call("local/fixture", "who", "[]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "[\"local/caller\",\"local/fixture\"]"),
          "an exported function is told who called it (call_caller), and its own id", out);
    st = call("local/fixture", "badUtf8", "[]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_FAILED && strstr(why, "not UTF-8"), "a result that is not UTF-8 is refused", why);
    st = call("local/fixture", "deep", "[]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_FAILED && strstr(why, "deep"), "a result more than 8 arrays deep is refused", why);
    st = call("local/fixture", "notFinite", "[]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_FAILED && strstr(why, "not finite"), "a number that is not finite is refused", why);
    st = call("local/fixture", "echo", "[[[[[[[[[1]]]]]]]]]", out, sizeof out, why, sizeof why);
    check(st == LSN_E_ARGUMENT && strstr(why, "deep"), "arguments more than 8 arrays deep are refused", why);
    st = call("local/fixture", "late", "[]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-5"), "a registration after the entry is LSN_E_STATE", out);

    /* storage (1.1): the permission, the arguments, the values both ways */
    st = call("local/fixture", "store", "[0,\"a\",\"{\\\"x\\\":1}\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-9") && !stored("a"), "storage without the permission in mod.json: LSN_E_DENIED", out);
    lsn_core_allow_storage(fx, 1);
    st = call("local/fixture", "store", "[0,\"a\",\"{\\\"x\\\":[1,\\\"two\\\"]}\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "0") && stored("a"), "storage_set keeps a value (an object)", out);
    st = call("local/fixture", "load", "[0,\"a\",256]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "[0,\"{\\\"x\\\":[1,\\\"two\\\"]}\",16]"), "storage_get gives it back, and the bytes it took",
          out);
    st = call("local/fixture", "load", "[0,\"a\",8]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "[-4,null,16]"), "a buffer too small: LSN_E_LIMIT, and the bytes it needs", out);
    st = call("local/fixture", "load", "[1,\"a\",256]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "[-3,null,0]"), "another scope's key: LSN_E_UNKNOWN", out);
    st = call("local/fixture", "store", "[0,\"b\",\"{not json\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-1") && !stored("b"), "text that is not JSON: LSN_E_ARGUMENT, nothing kept", out);
    st = call("local/fixture", "store", "[0,\"b\",\"1 2\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-1"), "two values are not one", out);
    st = call("local/fixture", "store", "[3,\"b\",\"1\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-1"), "a scope out of range: LSN_E_ARGUMENT", out);
    st = call("local/fixture", "store", "[0,\"\",\"1\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-1"), "an empty key: LSN_E_ARGUMENT", out);
    char longkey[300 + 64];
    memset(out, 0, sizeof out);
    snprintf(longkey, sizeof longkey, "[0,\"%0257d\",\"1\"]", 0);
    st = call("local/fixture", "store", longkey, out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-1"), "a key of 257 bytes: LSN_E_ARGUMENT", out);
    st = call("local/fixture", "store", "[2,\"newer\",\"1\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-10"), "a scope a newer version wrote: LSN_E_NEWER", out);
    st = call("local/fixture", "store", "[2,\"q\",\"\\\"full\\\"\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "-4"), "past a quota: LSN_E_LIMIT", out);
    st = call("local/fixture", "store", "[0,\"a\",\"null\"]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "0") && !stored("a"), "\"null\" takes the key out", out);
    st = call("local/fixture", "store", "[0,\"c\",\"true\"]", out, sizeof out, why, sizeof why);
    st = call("local/fixture", "store", "[0,\"c\",null]", out, sizeof out, why, sizeof why);
    check(st == LSN_OK && !strcmp(out, "0") && !stored("c"), "NULL takes the key out too", out);

    /* guest memory: the ranges */
    check(lsn_core_mem_check(0x10010, 16, 0) == LSN_OK, "a range inside data reads", NULL);
    check(lsn_core_mem_check(0x10010, 16, 1) == LSN_OK, "a range inside data is written", NULL);
    check(lsn_core_mem_check(0x10ff0, 32, 0) == LSN_E_RANGE, "a range past the end of its part is refused", NULL);
    check(lsn_core_mem_check(0x10800, 0, 0) == LSN_E_RANGE, "an empty range is refused", NULL);
    check(lsn_core_mem_check(0x10800, UINT64_MAX - 0x400, 0) == LSN_E_RANGE,
          "a range whose end wraps past 2^64 is refused (the map's own check would take it)", NULL);
    check(lsn_core_mem_check(UINT64_MAX - 8, 16, 0) == LSN_E_RANGE, "a range at the top of the address space wraps", NULL);
    check(lsn_core_mem_check(0x20000, 4, 0) == LSN_OK && lsn_core_mem_check(0x20000, 4, 1) == LSN_E_RANGE,
          "code is read, never written", NULL);
    check(lsn_core_mem_check(0x30000, 4, 0) == LSN_E_RANGE, "Longshot's own memory is refused", NULL);
    check(lsn_core_mem_check(0x40000, 4, 0) == LSN_E_RANGE, "unmapped memory is refused", NULL);
    const uint8_t put[4] = {1, 2, 3, 4};
    uint8_t got[4] = {0};
    check(table.mem_write(fx, 0x10100, put, 4) == LSN_OK && table.mem_read(fx, 0x10100, got, 4) == LSN_OK &&
          !memcmp(got, put, 4) && data[0x100] == 1, "mem_write and mem_read copy through the map", NULL);
    check(table.mem_read(fx, 0x10800, got, UINT64_MAX - 0x400) == LSN_E_RANGE, "mem_read refuses a wrapping range", NULL);
    check(table.mem_write(fx, 0x20000, put, 4) == LSN_E_RANGE && code[0] == 0, "mem_write leaves code alone", NULL);

    /* the end */
    lsn_core_shutdown();
    lsn_core_shutdown();
    check(count("goodbye after 1202 frames") == 1, "the shutdown callbacks run once (its 1200 frames and the stats' 2)",
          logbuf);
    return failed;
}
