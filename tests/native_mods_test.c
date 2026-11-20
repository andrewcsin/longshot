/* tests/test_native_mods.py's driver: host/modapi/native_core.c, the real loader, over a fake host (the log, the clock and
   a made-up guest memory map) and a fake table for the game's members (sites, settings), against libraries the build's own
   commands made (nx2/native_mods.py): modapi/examples/native-hello, the fixture (tests/native_mods_fixture.c) and the
   fixture built for the next major version.

     native_mods_test <native-hello library> <fixture library> <newer fixture library>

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
void hos_mem_copy_out(uint64_t a, void *dst, uint64_t n) { memcpy(dst, at(a), (size_t)n); }
void hos_mem_copy_in(uint64_t a, const void *src, uint64_t n) { memcpy(at(a), src, (size_t)n); }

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
    const LsnStatus st = lsn_core_call(mod, fn, args, strlen(args), &res, &len, why, why_cap);
    snprintf(out, cap, "%s", res ? res : "");
    free(res);
    return st;
}

int main(int argc, char **argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: native_mods_test <native-hello> <fixture> <newer fixture>\n");
        return 2;
    }
    LsnApi table;
    memset(&table, 0, sizeof table);
    lsn_core_api_base(&table);
    table.listen_site = fake_listen_site;
    table.listen_own_site = fake_listen_own;
    char why[512], out[512];

    /* the version: a library built for the next major is refused before its entry sees the table */
    LsnMod *newer = lsn_core_open("local/newer", "", argv[3], why, sizeof why);
    check(!newer && strstr(why, "built for native API 2.0"), "a mod built for a newer major version is refused", why);
    check(!logged("the newer fixture's entry ran"), "the refused mod's entry never got the table", logbuf);
    check(!lsn_core_find("local/newer"), "a refused mod is not kept", NULL);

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
    check(count("goodbye after 1200 frames") == 1, "the shutdown callbacks run once", logbuf);
    return failed;
}
