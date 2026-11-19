"""The Debug tools' Progress editor, the host side (host/oot_progress.c): reads of the game's flags from the menu's thread, the
queue of changes Link's update makes through the game's own setters, and the travel it shares with the teleport.

host/oot_progress.c is compiled with -Wall -Wextra -Werror into a fixture with a flat fake guest memory that holds a game-data
manager the fixture builds itself (hash tables, entries, rings, a sorted key table), the game's four setters (Bool, Int, Enum, key) as stand-ins that
take a ring slot as the game's do and a drain that applies them as its per-frame applier does, the event manager, and
host/hos_main.c's teleport (cut out by its text: oot_teleport_ready, oot_teleport_send, oot_teleport, oot_travel) over a stand-in
event request. No game, save or GPU, and nothing of the game's data: the fixture makes up every flag it reads and sets. It checks:

- reads: a Bool, an Int, an Enum and a key found, a flag the game has none of, a flag of another type, a pointer outside the guest window,
  a table that wraps or has no empty slot, the sentinel, -1 while no save is loaded; the binary search of a thousand 64-bit keys
  sorted as unsigned (half of them above 2^63);
- apply: refused with no save loaded, while Link is not updated, while a batch waits, with no change, more than 1,024 and a
  change that can never be made; tickets (the wrap past INT_MAX), states 0, 1, 2 and -1;
- the update: order kept, 32 changes an update, ring-full stop and resume, give-up after 120 updates without progress, the
  flags the game has none of skipped, a setter that is not there stopping the batch, the lock never held across a guest call,
  the guest registers put back, a batch cut off by a gap in Link's updates;
- pouch changes through the hook (names checked), the travel waiting for an event or a load and then building the same request
  as the teleport with the three strings, the log lines (rate-limited, one line a change with HOS_OOT_TRACE_PROGRESS);
- the table's teleports still build the request they did, for every destination and both ages, with the log lines they had;
- the wiring: the hook in Link's update after the action dispatch, host/rx_backend.c's table after main_thread_times.

python -I -B tests/test_oot_progress_host.py [--cc gcc]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

# (the host file with a guest memory of its own: a flat buffer from BASE; hos.h is the stand-in below)
HEAD = r'''
#define HOS_H
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu/vk/compat/longshot_env.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define BASE 0x84000000ull
#define SIZE 0x1000000ull
static unsigned char mem[SIZE];
static void *hos_guest_range(uint64_t a, uint64_t n) { return a >= BASE && n <= SIZE && a - BASE <= SIZE - n ? mem + (a - BASE) : NULL; }
static uint8_t *at(uint64_t a) { CHECK(a >= BASE && a < BASE + SIZE); return mem + (a - BASE); }
#define A64_PTR(a) at(a)
static uint32_t ld32(uint64_t a) { uint32_t v; memcpy(&v, at(a), 4); return v; }
static uint64_t ld64(uint64_t a) { uint64_t v; memcpy(&v, at(a), 8); return v; }
static void st32(uint64_t a, uint32_t v) { memcpy(at(a), &v, 4); }
static void st64(uint64_t a, uint64_t v) { memcpy(at(a), &v, 8); }
static uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return *at(a); }
static uint64_t recomp_load32(Ctx *c, uint64_t a) { (void)c; return ld32(a); }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; return ld64(a); }
static void recomp_store8(Ctx *c, uint64_t a, uint64_t v) { (void)c; *at(a) = (uint8_t)v; }
static void recomp_store32(Ctx *c, uint64_t a, uint64_t v) { (void)c; st32(a, (uint32_t)v); }
static void recomp_store64(Ctx *c, uint64_t a, uint64_t v) { (void)c; st64(a, v); }
static void recomp_store32_sp(Ctx *c, uint64_t a, uint64_t v) { recomp_store32(c, a, v); }
static void recomp_store64_sp(Ctx *c, uint64_t a, uint64_t v) { recomp_store64(c, a, v); }

static int64_t clock_ns = 100000000000LL;
static int64_t hos_now_ns(void) { return clock_ns; }
enum { STRINGS = 0x84f00000 };
static uint64_t hos_sys_alloc(uint64_t size, uint64_t align) { (void)size, (void)align; return STRINGS; }
static char said[65536];
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const size_t n = strlen(said);
    CHECK(n + 600 < sizeof said);
    vsnprintf(said + n, sizeof said - n, fmt, ap);
    va_end(ap);
    strcat(said, "\n");
}
static int lines(const char *prefix) {   /* (the log's lines that start with prefix) */
    int n = 0;
    for (const char *p = said; *p; p = strchr(p, '\n') + 1)
        if (!strncmp(p, prefix, strlen(prefix))) n++;
    return n;
}
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int lock_depth;
static void AcquireSRWLockExclusive(SRWLOCK *l) { CHECK(!*l); *l = 1, lock_depth++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { CHECK(*l); *l = 0, lock_depth--; }
static void put_env(const char *name, const char *value) {
#ifdef _WIN32
    char s[128];
    snprintf(s, sizeof s, "%s=%s", name, value ? value : "");
    _putenv(s);
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}
#include "host/oot_progress.h"

/* ---- the stand-in game: a GameDataMgr at MGR whose containers the fixture builds as the game lays them out */
enum { HOLDER = 0x84010000, MGR = 0x84020000, POUCH = 0x84030000, EVENTS_HOLDER = 0x84040000, EVENTS = 0x84050000,
       BOOL_ENT = 0x84100000, BOOL_TAB = 0x84110000, BOOL_RING = 0x84120000,
       INT_ENT = 0x84200000, INT_TAB = 0x84210000, INT_RING = 0x84220000,
       ENUM_ENT = 0x84240000, ENUM_TAB = 0x84250000, ENUM_RING = 0x84260000,
       KEY_REC = 0x84300000, KEY_RING = 0x84320000, ENTRIES = 0x84400000, NAMES = 0x84410000,
       GAMEDATA_SLOT = 0x84c9e180, EVENTMGR_SLOT = 0x84c9e090, POUCH_SLOT = 0x84e98e28, STACK_TOP = 0x84e60000,
       K_BOOL = 0x008, K_INT = 0x0c8, K_ENUM = 0x248, K_KEYS = 0xc58, ACTOR = 0x84500000 };
static unsigned bool_cap = 257, int_cap = 257;   /* (the hash tables' sizes the next game_reset makes) */

static char ev[16384];   /* (what the game's functions were called with, in order) */
static void evlog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const size_t n = strlen(ev);
    CHECK(n + 200 < sizeof ev);
    vsnprintf(ev + n, sizeof ev - n, fmt, ap);
    va_end(ap);
    strcat(ev, "\n");
}
static int ev_is(const char *want) { return !strcmp(ev, want); }

static void container(uint64_t k, uint64_t ent, uint64_t tab, uint32_t tab_cap, uint64_t ring, uint32_t ring_cap) {
    st32(k + 0x08, 0), st64(k + 0x10, ent), st64(k + 0x18, tab), st32(k + 0x24, tab_cap);
    st32(k + 0x28, ring_cap), st64(k + 0x30, ring), st32(k + 0x38, 0);
}
static void game_reset(void) {
    memset(mem, 0, sizeof mem);
    st64(GAMEDATA_SLOT, HOLDER), st64(HOLDER, MGR), st64(POUCH_SLOT, POUCH);
    st64(EVENTMGR_SLOT, EVENTS_HOLDER), st64(EVENTS_HOLDER, EVENTS);
    container(MGR + K_BOOL, BOOL_ENT, BOOL_TAB, bool_cap, BOOL_RING, 1000);
    container(MGR + K_INT, INT_ENT, INT_TAB, int_cap, INT_RING, 1000);
    container(MGR + K_ENUM, ENUM_ENT, ENUM_TAB, 257, ENUM_RING, 1000);
    st32(MGR + K_KEYS, 0), st64(MGR + K_KEYS + 8, KEY_REC), st32(MGR + K_KEYS + 0x10, 1000), st64(MGR + K_KEYS + 0x18, KEY_RING);
    st32(MGR + K_KEYS + 0x20, 0);
    clock_ns += 20000000000LL;   /* (a new game: the log's window and the teleport's throttle are over) */
    ev[0] = said[0] = 0;
}
static void add_entry(uint64_t k, unsigned stride, uint32_t hash, unsigned live_at, int32_t live, int bytes) {
    const uint32_t count = ld32(k + 8), cap = ld32(k + 0x24);
    const uint64_t ent = ld64(k + 0x10) + (uint64_t)count * stride, tab = ld64(k + 0x18);
    CHECK(count < cap);
    memset(at(ent), 0x5a, stride);   /* (the other fields hold what the reader must not take for the value) */
    if (bytes == 1) *at(ent + live_at) = (uint8_t)live;
    else st32(ent + live_at, (uint32_t)live);
    uint32_t i = hash % cap;
    while (ld32(tab + 8ull * i)) i = (i + 1) % cap;
    st32(tab + 8ull * i, hash), st32(tab + 8ull * i + 4, count), st32(k + 8, count + 1);
}
static void add_bool(uint32_t hash, int live) { add_entry(MGR + K_BOOL, 0x18, hash, 0x16, live, 1); }
static void add_int(uint32_t hash, int32_t live) { add_entry(MGR + K_INT, 0x28, hash, 0x1c, live, 4); }
static void add_enum(uint32_t hash, uint32_t live) { add_entry(MGR + K_ENUM, 0x38, hash, 0x1c, (int32_t)live, 4); }
static void set_keys(const uint64_t *keys, const uint8_t *live, uint32_t n) {   /* (sorted ascending, as unsigned) */
    for (uint32_t i = 0; i < n; i++) {
        memset(at(KEY_REC + i * 16ull), 0x5a, 16);
        st64(KEY_REC + i * 16ull, keys[i]), *at(KEY_REC + i * 16ull + 0xc) = live[i];
    }
    st32(MGR + K_KEYS, n);
}
static uint64_t find_entry(uint64_t k, unsigned stride, uint32_t hash) {
    const uint32_t cap = ld32(k + 0x24);
    for (uint32_t i = hash % cap, n = 0; n < cap; n++, i = (i + 1) % cap) {
        if (ld32(ld64(k + 0x18) + 8ull * i) == hash) return ld64(k + 0x10) + (uint64_t)ld32(ld64(k + 0x18) + 8ull * i + 4) * stride;
        if (!ld32(ld64(k + 0x18) + 8ull * i)) break;
    }
    return 0;
}
static int key_index(uint64_t key) {   /* (the game's binary search, unsigned) */
    uint32_t lo = 0, hi = ld32(MGR + K_KEYS);
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        const uint64_t k = ld64(KEY_REC + mid * 16ull);
        if (k == key) return (int)mid;
        if (k < key) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}
/* the game's per-frame applier: the ring's slots in order into the live values, then the ring empty */
static void drain(void) {
    uint64_t k = MGR + K_BOOL, ring = ld64(k + 0x30);
    for (uint32_t s = 0, n = ld32(k + 0x38) & 0xfffff; s < n; s++) {
        const uint64_t e = find_entry(k, 0x18, ld32(ring + s * 8ull + 4));
        CHECK(e);
        *at(e + 0x16) = *at(ring + s * 8ull);
    }
    st32(k + 0x38, ld32(k + 0x38) & ~0xfffffu);
    k = MGR + K_INT, ring = ld64(k + 0x30);
    for (uint32_t s = 0, n = ld32(k + 0x38) & 0xfffff; s < n; s++) {
        const uint64_t e = find_entry(k, 0x28, ld32(ring + s * 12ull + 4));
        CHECK(e);
        st32(e + 0x1c, ld32(ring + s * 12ull));
    }
    st32(k + 0x38, ld32(k + 0x38) & ~0xfffffu);
    k = MGR + K_ENUM, ring = ld64(k + 0x30);
    for (uint32_t s = 0, n = ld32(k + 0x38) & 0xfffff; s < n; s++) {
        const uint64_t e = find_entry(k, 0x38, ld32(ring + s * 8ull + 4));
        CHECK(e);
        st32(e + 0x1c, ld32(ring + s * 8ull));
    }
    st32(k + 0x38, ld32(k + 0x38) & ~0xfffffu);
    k = MGR + K_KEYS, ring = ld64(k + 0x18);
    for (uint32_t s = 0, n = ld32(k + 0x20) & 0xfffff; s < n; s++) *at(KEY_REC + ld32(ring + s * 8ull + 4) * 16ull + 0xc) = *at(ring + s * 8ull);
    st32(k + 0x20, ld32(k + 0x20) & ~0xfffffu);
}
static void clobber(Ctx *c) { c->x[0] = 0xdead, c->x[1] = 0xbeef, c->x[2] = 0xf00d, c->x[30] = 0xcafe, c->x[31] -= 0x100; }
static void game_set_bool(Ctx *c) {   /* f_806a2b20(mgr, value, hash) */
    CHECK(lock_depth == 0 && c->x[0] == MGR);
    const uint64_t k = MGR + K_BOOL, ring = ld64(k + 0x30);
    const uint32_t word = ld32(k + 0x38), taken = word & 0xfffff;
    CHECK(taken < ld32(k + 0x28));   /* (the game ends when its ring is full) */
    *at(ring + taken * 8ull) = (uint8_t)(c->x[1] & 1), st32(ring + taken * 8ull + 4, (uint32_t)c->x[2]);
    st32(k + 0x38, word + 1);
    evlog("bool %08x %d", (unsigned)c->x[2], (int)(c->x[1] & 1));
    clobber(c);
}
static void game_set_int(Ctx *c) {   /* f_80183b70(mgr, value, hash) */
    CHECK(lock_depth == 0 && c->x[0] == MGR);
    const uint64_t k = MGR + K_INT, ring = ld64(k + 0x30);
    const uint32_t word = ld32(k + 0x38), taken = word & 0xfffff;
    CHECK(taken < ld32(k + 0x28));
    st32(ring + taken * 12ull, (uint32_t)c->x[1]), st32(ring + taken * 12ull + 4, (uint32_t)c->x[2]), st32(ring + taken * 12ull + 8, 0);
    st32(k + 0x38, word + 1);
    evlog("int %08x %d", (unsigned)c->x[2], (int)(int32_t)c->x[1]);
    clobber(c);
}
static void game_set_enum(Ctx *c) {   /* f_80400980(mgr, the enumerator's hash, hash) */
    CHECK(lock_depth == 0 && c->x[0] == MGR);
    const uint64_t k = MGR + K_ENUM, ring = ld64(k + 0x30);
    const uint32_t word = ld32(k + 0x38), taken = word & 0xfffff;
    CHECK(taken < ld32(k + 0x28));
    st32(ring + taken * 8ull, (uint32_t)c->x[1]), st32(ring + taken * 8ull + 4, (uint32_t)c->x[2]);
    st32(k + 0x38, word + 1);
    evlog("enum %08x %08x", (unsigned)c->x[2], (unsigned)c->x[1]);
    clobber(c);
}
static void game_set_key(Ctx *c) {   /* f_83781720(mgr, value, key) */
    CHECK(lock_depth == 0 && c->x[0] == MGR);
    const uint64_t k = MGR + K_KEYS, ring = ld64(k + 0x18);
    const uint32_t word = ld32(k + 0x20), taken = word & 0xfffff;
    CHECK(taken < ld32(k + 0x10));
    const int index = key_index(c->x[2]);
    CHECK(index >= 0);
    *at(ring + taken * 8ull) = (uint8_t)(c->x[1] & 1), st32(ring + taken * 8ull + 4, (uint32_t)index);
    st32(k + 0x20, word + 1);
    evlog("key %016llx %d", (unsigned long long)c->x[2], (int)(c->x[1] & 1));
    clobber(c);
}
static void game_get_bool(Ctx *c) {   /* f_8022d9c0(mgr, out, hash) */
    const uint64_t e = find_entry(MGR + K_BOOL, 0x18, (uint32_t)c->x[2]);
    c->x[0] = e != 0;
    if (e) *at(c->x[1]) = *at(e + 0x16);
}
static struct Request { char event[64]; int n, type[8], value[8]; char name[8][32], text[8][128]; } requests[64];
static int nrequests, starter_calls, released, answer = 1;
static void game_make_arg(Ctx *c) {   /* an empty EventRequestArg: 8 entries with room for their names, and the event's name */
    const uint64_t arg = c->x[0];
    st32(arg, 8), st64(arg + 8, ENTRIES), st32(arg + 16, 0);
    for (uint32_t i = 0; i < 8; i++) st64(ENTRIES + i * 200 + 8, NAMES + i * 64), st32(ENTRIES + i * 200 + 16, 64);
    st64(arg + 6800, NAMES + 0x1000), st32(arg + 6808, 64);
}
static void game_request(Ctx *c) {   /* f_80d9a820(events, arg): what the request says */
    struct Request *r = &requests[nrequests++];
    const uint64_t arg = c->x[1];
    CHECK(nrequests <= 64);
    snprintf(r->event, sizeof r->event, "%s", (const char *)at(ld64(arg + 6800)));
    r->n = (int)ld32(arg + 16);
    CHECK(r->n <= 8);
    for (int i = 0; i < r->n; i++) {
        const uint64_t e = ENTRIES + (uint64_t)i * 200;
        r->type[i] = (int)ld32(e);
        snprintf(r->name[i], sizeof r->name[i], "%s", (const char *)at(ld64(e + 8)));
        if (r->type[i] == 1) snprintf(r->text[i], sizeof r->text[i], "%s", (const char *)at(ld64(e + 152)));
        else r->value[i] = *at(e + 152);
    }
    c->x[0] = (uint64_t)answer;
}
static void game_set_link(Ctx *c) { (void)c; starter_calls++; }
static void game_release_link(Ctx *c) { (void)c; released++; }
static int have_set_bool = 1, have_set_int = 1, have_set_key = 1, have_set_enum = 1, have_make_arg = 1;
static A64Fn a64_lookup(uint64_t a) {
    switch (a) {
    case 0x8022d9c0ULL: return game_get_bool;
    case 0x806a2b20ULL: return have_set_bool ? game_set_bool : NULL;
    case 0x80183b70ULL: return have_set_int ? game_set_int : NULL;
    case 0x83781720ULL: return have_set_key ? game_set_key : NULL;
    case 0x80400980ULL: return have_set_enum ? game_set_enum : NULL;
    case 0x80d99f10ULL: return have_make_arg ? game_make_arg : NULL;
    case 0x80d9a820ULL: return game_request;
    case 0x802dc440ULL: return game_set_link;
    case 0x8022b6f0ULL: return game_release_link;
    }
    return NULL;
}
'''

# (after the host's teleport and the progress file: what the checks do)
MAIN = r'''
static int pouch_status = 2;
static int fake_pouch(Ctx *c, const char *name, int delta) {   /* (oot_pouch_change) */
    (void)c;
    CHECK(lock_depth == 0);
    evlog("pouch %s %d", name, delta);
    return pouch_status;
}
static Ctx c, original;
static const OotProgressHooks hooks = {fake_pouch, oot_travel};
static void tick(void) {   /* (one update of Link's) */
    clock_ns += 16666667;
    hos_oot_progress_update(&c, ACTOR, clock_ns, &hooks);
    CHECK(!memcmp(&c, &original, sizeof c) && lock_depth == 0);
}
static void ticks(int n) { while (n-- > 0) tick(); }
/* updates (a drain between each, as the game makes) until the batch is no longer waiting: its state */
static int finish(int ticket) {
    for (int i = 0; i < 400; i++) {
        const int s = hos_oot_progress_state(ticket);
        if (s) return s;
        tick(), drain();
    }
    return 0;
}
static int ev_lines(void) {
    int n = 0;
    for (const char *p = ev; *p; p = strchr(p, '\n') + 1) n++;
    return n;
}
static MkwVkFlag flag(int type, uint64_t key) { MkwVkFlag f = {(uint8_t)type, key}; return f; }
static MkwVkProgressOp op_set(int type, uint64_t key, int32_t value) {
    MkwVkProgressOp o;
    memset(&o, 0, sizeof o);
    o.op = MKWVK_PROGRESS_SET, o.flag = flag(type, key), o.value = value;
    return o;
}
static MkwVkProgressOp op_pouch(const char *name, int delta) {
    MkwVkProgressOp o;
    memset(&o, 0, sizeof o);
    o.op = MKWVK_PROGRESS_POUCH, o.value = delta, snprintf(o.text, sizeof o.text, "%s", name);
    return o;
}
static MkwVkProgressOp op_travel(const char *area, const char *start) {
    MkwVkProgressOp o;
    memset(&o, 0, sizeof o);
    o.op = MKWVK_PROGRESS_TRAVEL;
    snprintf(o.text, sizeof o.text, "%s", area);
    snprintf(o.text + strlen(area) + 1, sizeof o.text - strlen(area) - 1, "%s", start);
    return o;
}
static int read1(int type, uint64_t key) {
    MkwVkFlag f = flag(type, key);
    int32_t v = 12345;
    CHECK(hos_oot_progress_read(&f, 1, &v) == 1);
    return v;
}
static const int NONE = MKWVK_FLAG_NONE;
static int cmp_u64(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
/* n made-up keys, sorted as unsigned, none twice or 0: how many are left */
static int sorted_keys(uint64_t *keys, uint8_t *live, int n, uint64_t seed) {
    uint64_t s = seed;
    for (int i = 0; i < n; i++) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        keys[i] = s ? s : 1;
    }
    qsort(keys, (size_t)n, sizeof keys[0], cmp_u64);
    int m = 0;
    for (int i = 0; i < n; i++)
        if (!m || keys[i] != keys[m - 1]) keys[m++] = keys[i];
    for (int i = 0; i < m; i++) live[i] = (uint8_t)(keys[i] >> 9 & 1);
    return m;
}

static void reads(void) {
    MkwVkFlag f[8];
    int32_t v[8];
    game_reset();
    st64(POUCH_SLOT, 0);   /* (the title: the game's data is made, no save's pouch) */
    f[0] = flag(MKWVK_FLAG_BOOL, 0x11111111);
    CHECK(hos_oot_progress_read(f, 1, v) == -1);
    st64(POUCH_SLOT, POUCH), st64(HOLDER, 0);
    CHECK(hos_oot_progress_read(f, 1, v) == -1);   /* (no manager) */
    st64(HOLDER, MGR), st64(GAMEDATA_SLOT, 0);
    CHECK(hos_oot_progress_read(f, 1, v) == -1);   /* (no holder) */
    st64(GAMEDATA_SLOT, 0x90000000ull);
    CHECK(hos_oot_progress_read(f, 1, v) == -1);   /* (a holder outside the guest) */
    st64(GAMEDATA_SLOT, HOLDER), st64(HOLDER, 0x80000ull);
    CHECK(hos_oot_progress_read(f, 1, v) == -1);   /* (a manager in the first megabyte) */
    st64(HOLDER, MGR);
    CHECK(hos_oot_progress_read(f, 0, v) == 0 && hos_oot_progress_read(f, -1, v) == -1);
    CHECK(hos_oot_progress_read(NULL, 1, v) == -1 && hos_oot_progress_read(f, 1, NULL) == -1);

    add_bool(0x11111111, 1), add_bool(0x22222222, 0), add_bool(0x66666666, 3);
    add_int(0x33333333, 123456), add_int(0x44444444, -7), add_int(0x55555555, 0), add_int(0x77777777, INT_MIN + 1);
    add_enum(0xe0000001u, 0xdeadbeefu), add_enum(0xe0000002u, 0), add_enum(0x11111111u, 0x7fffffffu);
    const uint64_t keys[] = {5, 0x1000, 0x7fffffffffffffffull, 0x8000000000000000ull, 0xdeadbeef00000001ull, 0xfffffffffffffff0ull};
    const uint8_t live[] = {1, 0, 1, 1, 0, 1};
    set_keys(keys, live, 6);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x11111111) == 1 && read1(MKWVK_FLAG_BOOL, 0x22222222) == 0);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x66666666) == 1);   /* (a Bool is 0 or 1) */
    CHECK(read1(MKWVK_FLAG_INT, 0x33333333) == 123456 && read1(MKWVK_FLAG_INT, 0x44444444) == -7);
    CHECK(read1(MKWVK_FLAG_INT, 0x55555555) == 0 && read1(MKWVK_FLAG_INT, 0x77777777) == INT_MIN + 1);
    CHECK(read1(MKWVK_FLAG_ENUM, 0xe0000001u) == (int32_t)0xdeadbeefu && read1(MKWVK_FLAG_ENUM, 0xe0000002u) == 0);   /* (the hash as an int32) */
    CHECK(read1(MKWVK_FLAG_ENUM, 0x11111111u) == 0x7fffffff && read1(MKWVK_FLAG_BOOL, 0x11111111) == 1);   /* (one hash, a Bool and an Enum) */
    for (int i = 0; i < 6; i++) CHECK(read1(MKWVK_FLAG_KEY64, keys[i]) == live[i]);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x99999999) == NONE && read1(MKWVK_FLAG_INT, 0x99999999) == NONE);
    CHECK(read1(MKWVK_FLAG_ENUM, 0x99999999) == NONE);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x33333333) == NONE && read1(MKWVK_FLAG_INT, 0x11111111) == NONE);   /* (the other type's) */
    CHECK(read1(MKWVK_FLAG_ENUM, 0x33333333) == NONE && read1(MKWVK_FLAG_ENUM, 0x22222222) == NONE && read1(MKWVK_FLAG_BOOL, 0xe0000001u) == NONE);
    CHECK(read1(MKWVK_FLAG_BOOL, 0) == NONE && read1(MKWVK_FLAG_INT, 0) == NONE && read1(MKWVK_FLAG_ENUM, 0) == NONE);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x100000000ull + 0x11111111) == NONE && read1(MKWVK_FLAG_INT, 0x133333333ull) == NONE);
    CHECK(read1(MKWVK_FLAG_ENUM, 0x1e0000001ull) == NONE);
    CHECK(read1(7, 0x11111111) == NONE && read1(4, 0x11111111) == NONE);
    const uint64_t absent[] = {0, 1, 6, 0xfff, 0x1001, 0x7ffffffffffffffeull, 0x8000000000000001ull, 0xdeadbeef00000000ull,
                               0xfffffffffffffff1ull, 0xffffffffffffffffull};
    for (int i = 0; i < 10; i++) CHECK(read1(MKWVK_FLAG_KEY64, absent[i]) == NONE);
    /* many at once, in the order asked, the game's values changing between two reads */
    f[0] = flag(MKWVK_FLAG_INT, 0x33333333), f[1] = flag(MKWVK_FLAG_BOOL, 0x99999999), f[2] = flag(MKWVK_FLAG_KEY64, keys[2]);
    f[3] = flag(MKWVK_FLAG_BOOL, 0x22222222), f[4] = flag(MKWVK_FLAG_ENUM, 0xe0000002u);
    CHECK(hos_oot_progress_read(f, 5, v) == 5 && v[0] == 123456 && v[1] == NONE && v[2] == 1 && v[3] == 0 && v[4] == 0);
    *at(find_entry(MGR + K_BOOL, 0x18, 0x22222222) + 0x16) = 1;
    st32(find_entry(MGR + K_ENUM, 0x38, 0xe0000002u) + 0x1c, 0x80000001u);
    CHECK(hos_oot_progress_read(f, 5, v) == 5 && v[3] == 1 && v[4] == INT_MIN + 1);
    CHECK(lock_depth == 0);
}

static void search(void) {
    /* the sorted key table: every key found, the ones beside it not, sizes from 1 up, half of them above 2^63 */
    static uint64_t keys[1000];
    static uint8_t live[1000];
    const int sizes[] = {1, 2, 3, 4, 7, 100, 1000};
    for (unsigned s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        const int n = sorted_keys(keys, live, sizes[s], 0x9e3779b97f4a7c15ull + s);
        game_reset();
        set_keys(keys, live, (uint32_t)n);
        int high = 0;
        for (int i = 0; i < n; i++) {
            CHECK(read1(MKWVK_FLAG_KEY64, keys[i]) == live[i]);
            high += (int)(keys[i] >> 63);
            const uint64_t next = keys[i] + 1;
            if (next && (i + 1 == n || keys[i + 1] != next)) CHECK(read1(MKWVK_FLAG_KEY64, next) == NONE);
            const uint64_t before = keys[i] - 1;
            if (keys[i] > 1 && (!i || keys[i - 1] != before)) CHECK(read1(MKWVK_FLAG_KEY64, before) == NONE);
        }
        if (n >= 100) CHECK(high > n / 4 && high < n - n / 4);
        CHECK(read1(MKWVK_FLAG_KEY64, 0) == NONE);
    }
    /* hash tables: keys that meet in one slot, a probe that wraps past the end, a table with no empty slot */
    bool_cap = 7;
    game_reset();
    const uint32_t meet[] = {7, 14, 21, 6, 13, 20, 27};
    for (int i = 0; i < 7; i++) add_bool(meet[i], i & 1);
    for (int i = 0; i < 7; i++) CHECK(read1(MKWVK_FLAG_BOOL, meet[i]) == (i & 1));   /* (a full table) */
    CHECK(read1(MKWVK_FLAG_BOOL, 35) == NONE && read1(MKWVK_FLAG_BOOL, 8) == NONE);
    bool_cap = 257;
    /* a slot that names an entry past the count, a table of no size */
    game_reset();
    add_bool(0x11111111, 1);
    st32(BOOL_TAB + 8ull * (0x11111111u % 257) + 4, 5);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x11111111) == NONE);
    game_reset();
    add_bool(0x11111111, 1);
    st32(MGR + K_BOOL + 0x24, 0);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x11111111) == NONE);
}

static void window(void) {
    /* pointers the game holds that lie outside the guest or in its first megabyte are never read */
    const uint64_t at_bad[] = {0x90000000ull, 0x1000ull, 0x84fffff8ull, 0xffffffffffff0000ull};
    for (unsigned i = 0; i < sizeof at_bad / sizeof at_bad[0]; i++) {
        const uint64_t bad = at_bad[i];
        const uint64_t k[] = {MGR + K_BOOL, MGR + K_INT, MGR + K_ENUM};
        const int type[] = {MKWVK_FLAG_BOOL, MKWVK_FLAG_INT, MKWVK_FLAG_ENUM};
        for (int t = 0; t < 3; t++) {
            for (int field = 0; field < 2; field++) {   /* (the table's pointer, the entries') */
                game_reset();
                add_bool(0x11111111, 1), add_int(0x33333333, 9), add_enum(0x55555555, 3);
                const uint32_t hash = t == 0 ? 0x11111111 : t == 1 ? 0x33333333 : 0x55555555;
                CHECK(read1(type[t], hash) != NONE);
                st64(k[t] + (field ? 0x10 : 0x18), bad);
                CHECK(read1(type[t], hash) == NONE);
            }
        }
        game_reset();
        const uint64_t one[] = {7};
        const uint8_t on[] = {1};
        set_keys(one, on, 1);
        CHECK(read1(MKWVK_FLAG_KEY64, 7) == 1);
        st64(MGR + K_KEYS + 8, bad);
        CHECK(read1(MKWVK_FLAG_KEY64, 7) == NONE);
    }
    game_reset();   /* (a count or a size that reaches past the window) */
    add_bool(0x11111111, 1), add_int(0x33333333, 9), add_enum(0x55555555, 3);
    const uint64_t one[] = {7};
    const uint8_t on[] = {1};
    set_keys(one, on, 1);
    st32(MGR + K_BOOL + 8, 0xffffffffu), st32(MGR + K_INT + 0x24, 0xffffffffu), st32(MGR + K_ENUM + 8, 0xffffffffu), st32(MGR + K_KEYS, 0xffffffffu);
    CHECK(read1(MKWVK_FLAG_BOOL, 0x11111111) == NONE && read1(MKWVK_FLAG_INT, 0x33333333) == NONE);
    CHECK(read1(MKWVK_FLAG_ENUM, 0x55555555) == NONE && read1(MKWVK_FLAG_KEY64, 7) == NONE);
}

static void refusals(void) {
    /* before Link's first update, and with no save: refused; nothing queued, no ticket used */
    game_reset();
    add_bool(0x11111111, 0);
    MkwVkProgressOp one = op_set(MKWVK_FLAG_BOOL, 0x11111111, 1);
    CHECK(hos_oot_progress_apply(&one, 1) == 0);   /* (Link has not been updated) */
    tick();
    CHECK(hos_oot_progress_state(1) == -1);
    st64(POUCH_SLOT, 0);
    CHECK(hos_oot_progress_apply(&one, 1) == 0);   /* (no save loaded) */
    st64(POUCH_SLOT, POUCH);
    CHECK(hos_oot_progress_apply(NULL, 1) == 0 && hos_oot_progress_apply(&one, 0) == 0 && hos_oot_progress_apply(&one, -1) == 0);
    static MkwVkProgressOp many[MKWVK_PROGRESS_MAX_OPS + 1];
    for (int i = 0; i <= MKWVK_PROGRESS_MAX_OPS; i++) many[i] = one;
    CHECK(hos_oot_progress_apply(many, MKWVK_PROGRESS_MAX_OPS + 1) == 0);
    /* a change that can never be made, alone and in a batch of good ones */
    MkwVkProgressOp bad[16];
    int nbad = 0;
    bad[nbad++] = one, bad[nbad - 1].op = 9;                                      /* (an op the host does not know) */
    bad[nbad++] = op_set(4, 1, 1);                                                /* (a flag type it does not know) */
    bad[nbad++] = op_set(MKWVK_FLAG_BOOL, 0x11111111, 2);                         /* (a Bool of 2) */
    bad[nbad++] = op_set(MKWVK_FLAG_KEY64, 7, -1);                                /* (a key of -1) */
    bad[nbad++] = op_pouch("Item_Bomb", 0);                                       /* (nothing to add) */
    bad[nbad++] = op_pouch("", 1);                                                /* (no name) */
    bad[nbad++] = op_pouch("Item.Bomb", 1);                                       /* (a name of other characters) */
    bad[nbad++] = op_pouch("Item Bomb", 1);
    bad[nbad++] = op_pouch("Item-Bomb", 1);
    bad[nbad++] = op_pouch("Item_\xc3\xa9", 1);
    bad[nbad++] = op_pouch("Item_Bomb\n", 1);
    bad[nbad] = op_pouch("x", 1), memset(bad[nbad].text, 'a', sizeof bad[nbad].text), nbad++;                  /* (no end of the name) */
    bad[nbad] = op_pouch("x", 1), memset(bad[nbad].text, 'a', 95), bad[nbad].text[95] = 0, nbad++;   /* (95 letters are 0x5f: the game takes up to that) */
    bad[nbad++] = op_travel("Market_Child", "");                                  /* (no start) */
    bad[nbad++] = op_travel("", "Market_Entrance");                               /* (no area) */
    bad[nbad++] = op_travel("Market Child", "Market_Entrance");
    CHECK(nbad == 16);
    for (int i = 0; i < nbad; i++) {
        if (i == 12) continue;   /* (the 95 letters: fine) */
        MkwVkProgressOp batch[3] = {one, bad[i], one};
        CHECK(hos_oot_progress_apply(&bad[i], 1) == 0 && hos_oot_progress_apply(batch, 3) == 0);
    }
    CHECK(ev_is("") && hos_oot_progress_state(1) == -1);
    /* the first accepted batch is ticket 1; while it waits a second is refused, with no change to it */
    const int t1 = hos_oot_progress_apply(&one, 1);
    CHECK(t1 == 1 && hos_oot_progress_state(t1) == 0);
    CHECK(hos_oot_progress_apply(&one, 1) == 0 && hos_oot_progress_state(t1) == 0 && hos_oot_progress_state(t1 + 1) == -1);
    CHECK(hos_oot_progress_state(0) == -1 && hos_oot_progress_state(-5) == -1 && hos_oot_progress_state(INT_MAX) == -1);
    CHECK(ev_is(""));   /* (nothing is made before Link's update) */
    CHECK(finish(t1) == 1);
    CHECK(ev_is("bool 11111111 1\n") && read1(MKWVK_FLAG_BOOL, 0x11111111) == 1);
    CHECK(hos_oot_progress_state(t1) == 1 && hos_oot_progress_state(t1 + 1) == -1);
    /* 1,024 are accepted */
    for (int i = 0; i < MKWVK_PROGRESS_MAX_OPS; i++) many[i] = op_set(MKWVK_FLAG_INT, 0x1000 + (uint32_t)i, i);   /* (the game has none) */
    const int t2 = hos_oot_progress_apply(many, MKWVK_PROGRESS_MAX_OPS);
    CHECK(t2 == 2 && finish(t2) == 1 && hos_oot_progress_state(t1) == -1);   /* (only the last is kept) */
}

static void order_and_pace(void) {
    game_reset();
    tick();
    /* a hundred Int sets: 32 an update, in order, all by the game's setter */
    static MkwVkProgressOp ops[110];
    static char want[16384];
    want[0] = 0;
    for (int i = 0; i < 100; i++) {
        add_int(0x1000 + (uint32_t)i, 0);
        ops[i] = op_set(MKWVK_FLAG_INT, 0x1000 + (uint32_t)i, i * 3 - 50);
        char line[64];
        snprintf(line, sizeof line, "int %08x %d\n", 0x1000 + i, i * 3 - 50);
        strcat(want, line);
    }
    int t = hos_oot_progress_apply(ops, 100);
    CHECK(t > 0);
    const int counts[4] = {32, 64, 96, 100};
    for (int u = 0; u < 4; u++) {
        tick();
        CHECK(ev_lines() == counts[u]);
        CHECK(hos_oot_progress_state(t) == (u == 3 ? 1 : 0));
    }
    CHECK(!strcmp(ev, want));
    drain();
    for (int i = 0; i < 100; i++) CHECK(read1(MKWVK_FLAG_INT, 0x1000 + (uint32_t)i) == i * 3 - 50);
    /* the four kinds in the order given, a Bool set twice ending as the second says */
    ev[0] = 0;
    add_bool(0xaaaa0001, 0), add_enum(0xaaaa0002u, 7);
    const uint64_t keys[] = {10, 0xfedcba9876543210ull};
    const uint8_t live[] = {0, 0};
    set_keys(keys, live, 2);
    ops[0] = op_set(MKWVK_FLAG_BOOL, 0xaaaa0001, 1);
    ops[1] = op_set(MKWVK_FLAG_KEY64, 0xfedcba9876543210ull, 1);
    ops[2] = op_set(MKWVK_FLAG_INT, 0x1000, 77);
    ops[3] = op_set(MKWVK_FLAG_BOOL, 0xaaaa0001, 0);
    ops[4] = op_set(MKWVK_FLAG_KEY64, 10, 1);
    ops[5] = op_set(MKWVK_FLAG_ENUM, 0xaaaa0002u, (int32_t)0xfeedf00du);
    t = hos_oot_progress_apply(ops, 6);
    CHECK(t > 0 && finish(t) == 1);
    CHECK(ev_is("bool aaaa0001 1\nkey fedcba9876543210 1\nint 00001000 77\nbool aaaa0001 0\nkey 000000000000000a 1\nenum aaaa0002 feedf00d\n"));
    CHECK(read1(MKWVK_FLAG_BOOL, 0xaaaa0001) == 0 && read1(MKWVK_FLAG_KEY64, 10) == 1 && read1(MKWVK_FLAG_KEY64, keys[1]) == 1);
    CHECK(read1(MKWVK_FLAG_INT, 0x1000) == 77 && read1(MKWVK_FLAG_ENUM, 0xaaaa0002u) == (int32_t)0xfeedf00du);
    CHECK(lines("progress: batch") >= 4);   /* (each batch said when it was queued and when it ended) */
}

static void ring_full(void) {
    /* a Bool ring of 8 holds ours up to 3 slots taken (the game's own sets in the same frame keep the other half) */
    game_reset();
    tick();
    st32(MGR + K_BOOL + 0x28, 8);
    MkwVkProgressOp ops[10];
    for (int i = 0; i < 10; i++) add_bool(0xbb000000u + (uint32_t)i, 0), ops[i] = op_set(MKWVK_FLAG_BOOL, 0xbb000000u + (uint32_t)i, 1);
    const int t = hos_oot_progress_apply(ops, 10);
    CHECK(t > 0);
    tick();
    CHECK(ev_is("bool bb000000 1\nbool bb000001 1\nbool bb000002 1\nbool bb000003 1\n"));
    CHECK(lines("progress: batch") == 2);   /* (queued, and waiting: said once) */
    tick();   /* (no drain: no room, nothing made, the batch waits) */
    CHECK(hos_oot_progress_state(t) == 0 && ev_lines() == 4 && lines("progress: batch") == 2);
    drain(), tick();
    CHECK(ev_lines() == 8 && hos_oot_progress_state(t) == 0);
    tick(), drain(), tick();
    CHECK(hos_oot_progress_state(t) == 1 && ev_lines() == 10);
    for (int i = 0; i < 10; i++) {
        char line[40];
        snprintf(line, sizeof line, "bool bb%06x 1\n", i);
        CHECK(strstr(ev, line));   /* (each once; the order is the ops') */
    }
    CHECK(strstr(ev, "bb000000 1\nbool bb000001 1\n") && strstr(ev, "bb000008 1\nbool bb000009 1\n"));
    drain();
    for (int i = 0; i < 10; i++) CHECK(read1(MKWVK_FLAG_BOOL, 0xbb000000u + (uint32_t)i) == 1);
    /* the room is read from the game: slots taken by the game's own sets leave less, a ring that is not a ring none */
    ev[0] = 0;
    for (int i = 0; i < 10; i++) ops[i] = op_set(MKWVK_FLAG_BOOL, 0xbb000000u + (uint32_t)i, 0);
    st32(MGR + K_BOOL + 0x38, 3);   /* (three taken: one of ours) */
    const int t2 = hos_oot_progress_apply(ops, 2);
    CHECK(t2 > 0);
    tick();
    CHECK(ev_is("bool bb000000 0\n") && hos_oot_progress_state(t2) == 0);
    st32(MGR + K_BOOL + 0x38, 0), tick();
    CHECK(ev_is("bool bb000000 0\nbool bb000001 0\n") && hos_oot_progress_state(t2) == 1);
    drain();
    st32(MGR + K_BOOL + 0x28, 0);   /* (a ring with no capacity) */
    ev[0] = 0;
    const int t3 = hos_oot_progress_apply(ops, 1);
    CHECK(t3 > 0);
    tick();
    CHECK(ev_is("") && hos_oot_progress_state(t3) == 0);
    st32(MGR + K_BOOL + 0x28, 1000), st64(MGR + K_BOOL + 0x30, 0x90000000ull);   /* (slots outside the guest) */
    tick();
    CHECK(ev_is("") && hos_oot_progress_state(t3) == 0);
    st64(MGR + K_BOOL + 0x30, BOOL_RING), tick();
    CHECK(ev_is("bool bb000000 0\n") && hos_oot_progress_state(t3) == 1);
    /* the same for the Int, Enum and key rings (their words and capacities are elsewhere) */
    drain();
    st32(MGR + K_INT + 0x28, 8), st32(MGR + K_INT + 0x38, 4);
    st32(MGR + K_KEYS + 0x10, 8), st32(MGR + K_KEYS + 0x20, 4);
    st32(MGR + K_ENUM + 0x28, 8), st32(MGR + K_ENUM + 0x38, 4);
    const uint64_t keys[] = {5};
    const uint8_t live[] = {0};
    set_keys(keys, live, 1);
    add_int(0x4242, 1), add_enum(0x4343, 0);
    ev[0] = 0;
    ops[0] = op_set(MKWVK_FLAG_INT, 0x4242, 5), ops[1] = op_set(MKWVK_FLAG_KEY64, 5, 1), ops[2] = op_set(MKWVK_FLAG_ENUM, 0x4343, 0x77);
    const int t4 = hos_oot_progress_apply(ops, 3);
    CHECK(t4 > 0);
    tick();
    CHECK(ev_is("") && hos_oot_progress_state(t4) == 0);
    st32(MGR + K_INT + 0x38, 3), tick();
    CHECK(ev_is("int 00004242 5\n"));
    tick();
    CHECK(ev_is("int 00004242 5\n") && hos_oot_progress_state(t4) == 0);
    st32(MGR + K_KEYS + 0x20, 3), tick();
    CHECK(ev_is("int 00004242 5\nkey 0000000000000005 1\n") && hos_oot_progress_state(t4) == 0);
    st32(MGR + K_ENUM + 0x38, 3), tick();
    CHECK(ev_is("int 00004242 5\nkey 0000000000000005 1\nenum 00004343 00000077\n") && hos_oot_progress_state(t4) == 1);
}

static void give_up(void) {
    game_reset();
    tick();
    st32(MGR + K_BOOL + 0x28, 8);
    MkwVkProgressOp ops[12];
    for (int i = 0; i < 8; i++) add_bool(0xcc000000u + (uint32_t)i, 0), ops[i] = op_set(MKWVK_FLAG_BOOL, 0xcc000000u + (uint32_t)i, 1);
    const int t = hos_oot_progress_apply(ops, 8);
    CHECK(t > 0);
    tick();   /* (4 made, then the ring is full and the game never drains it) */
    for (int i = 0; i < 119; i++) tick();
    CHECK(hos_oot_progress_state(t) == 0);
    tick();   /* (the 120th update without progress) */
    CHECK(hos_oot_progress_state(t) == 2);
    CHECK(ev_lines() == 4);   /* (what was applied stays, the rest is not tried again) */
    drain();
    ticks(3);
    CHECK(ev_lines() == 4 && lines("progress: batch") >= 3);
    /* progress resets the count: 100 updates stuck, a drain, 100 more stuck: still waiting */
    ev[0] = 0;
    for (int i = 0; i < 12; i++) ops[i] = op_set(MKWVK_FLAG_BOOL, 0xcc000000u + (uint32_t)(i % 8), 0);
    const int t2 = hos_oot_progress_apply(ops, 12);
    CHECK(t2 > 0 && t2 != t);
    tick();
    ticks(100);
    CHECK(hos_oot_progress_state(t2) == 0 && ev_lines() == 4);
    drain(), tick();
    ticks(100);
    CHECK(hos_oot_progress_state(t2) == 0 && ev_lines() == 8);
    drain(), tick();
    CHECK(hos_oot_progress_state(t2) == 1 && ev_lines() == 12);
}

static void skips_and_setters(void) {
    game_reset();
    tick();
    add_bool(0x1b001, 0), add_int(0x1b002, 0), add_enum(0x1b003, 0);
    const uint64_t keys[] = {7, 9};
    const uint8_t live[] = {0, 0};
    set_keys(keys, live, 2);
    MkwVkProgressOp ops[12];
    ops[0] = op_set(MKWVK_FLAG_BOOL, 0x1b001, 1);
    ops[1] = op_set(MKWVK_FLAG_BOOL, 0x1b999, 1);                 /* (the game has none) */
    ops[2] = op_set(MKWVK_FLAG_INT, 0x1b001, 4);                  /* (it has the Bool, not an Int of that name) */
    ops[3] = op_set(MKWVK_FLAG_KEY64, 8, 1);                      /* (no such key) */
    ops[4] = op_set(MKWVK_FLAG_BOOL, 0x100000000ull + 0x1b001, 1);   /* (more than 32 bits of hash) */
    ops[5] = op_set(MKWVK_FLAG_INT, 0x1b002, -9);
    ops[6] = op_set(MKWVK_FLAG_KEY64, 9, 1);
    ops[7] = op_set(MKWVK_FLAG_ENUM, 0x1b777, 5);                 /* (no such Enum) */
    ops[8] = op_set(MKWVK_FLAG_ENUM, 0x1b001, 5);                 /* (a Bool of that name) */
    ops[9] = op_set(MKWVK_FLAG_ENUM, 0x1b003, (int32_t)0xabcdef01u);
    int t = hos_oot_progress_apply(ops, 10);
    CHECK(t > 0 && finish(t) == 1);
    CHECK(ev_is("bool 0001b001 1\nint 0001b002 -9\nkey 0000000000000009 1\nenum 0001b003 abcdef01\n"));
    CHECK(read1(MKWVK_FLAG_KEY64, 7) == 0 && read1(MKWVK_FLAG_KEY64, 9) == 1 && read1(MKWVK_FLAG_INT, 0x1b002) == -9);
    CHECK(read1(MKWVK_FLAG_ENUM, 0x1b003) == (int32_t)0xabcdef01u);
    CHECK(strstr(said, "6 skipped") != NULL);   /* (the batch's end line counts what was skipped) */
    /* a setter the game does not have: the batch stops there, what came before stays */
    ev[0] = 0;
    have_set_int = 0;
    ops[0] = op_set(MKWVK_FLAG_BOOL, 0x1b001, 0), ops[1] = op_set(MKWVK_FLAG_INT, 0x1b002, 1), ops[2] = op_set(MKWVK_FLAG_BOOL, 0x1b001, 1);
    t = hos_oot_progress_apply(ops, 3);
    CHECK(t > 0);
    tick();
    CHECK(hos_oot_progress_state(t) == 2 && ev_is("bool 0001b001 0\n"));
    ticks(3);
    CHECK(ev_is("bool 0001b001 0\n"));
    have_set_int = 1;
    drain();
    /* no manager at the update (a load began): it waits */
    ev[0] = 0;
    t = hos_oot_progress_apply(ops, 3);
    CHECK(t > 0);
    st64(HOLDER, 0);
    ticks(5);
    CHECK(ev_is("") && hos_oot_progress_state(t) == 0);
    st64(HOLDER, MGR), tick();
    CHECK(ev_is("bool 0001b001 0\nint 0001b002 1\nbool 0001b001 1\n") && hos_oot_progress_state(t) == 1);
    /* the Bool, key and Enum setters the same: the batch ends at the one that is missing */
    const char *const made[3] = {"", "bool 0001b001 1\n", "bool 0001b001 1\nkey 0000000000000007 1\n"};
    for (int what = 0; what < 3; what++) {
        drain(), ev[0] = 0;
        have_set_bool = what != 0, have_set_key = what != 1, have_set_enum = what != 2;
        ops[0] = op_set(MKWVK_FLAG_BOOL, 0x1b001, 1), ops[1] = op_set(MKWVK_FLAG_KEY64, 7, 1), ops[2] = op_set(MKWVK_FLAG_ENUM, 0x1b003, 1);
        t = hos_oot_progress_apply(ops, 3);
        CHECK(t > 0);
        tick();
        CHECK(hos_oot_progress_state(t) == 2 && ev_is(made[what]));
    }
    have_set_bool = have_set_key = have_set_enum = 1;
}

static void pouch(void) {
    game_reset();
    tick();
    add_bool(0x2b001, 0);
    MkwVkProgressOp ops[4];
    ops[0] = op_pouch("Item_Bomb", 5), ops[1] = op_set(MKWVK_FLAG_BOOL, 0x2b001, 1), ops[2] = op_pouch("Item_Arrow_Normal", -3);
    pouch_status = -1;   /* (the pouch is not ready: nothing after it is made either) */
    int t = hos_oot_progress_apply(ops, 3);
    CHECK(t > 0);
    tick();
    CHECK(ev_is("pouch Item_Bomb 5\n") && hos_oot_progress_state(t) == 0);
    pouch_status = 2, ev[0] = 0;
    tick();
    CHECK(ev_is("pouch Item_Bomb 5\nbool 0002b001 1\npouch Item_Arrow_Normal -3\n") && hos_oot_progress_state(t) == 1);
    /* a pouch that is never ready ends the batch after 120 updates */
    drain(), ev[0] = 0, pouch_status = -1;
    t = hos_oot_progress_apply(ops, 1);
    CHECK(t > 0);
    ticks(119);
    CHECK(hos_oot_progress_state(t) == 0);
    tick();
    CHECK(hos_oot_progress_state(t) == 2);
    pouch_status = 2;
}

static const char *req_text(const struct Request *r, const char *name) {
    for (int i = 0; i < r->n; i++)
        if (!strcmp(r->name[i], name)) return r->text[i];
    return "";
}

static void travel(void) {
    game_reset();
    add_bool(0xcea220d3u, 1), add_bool(0xef2b60c2u, 0);   /* (the age and the map-loading flags the teleport reads) */
    nrequests = starter_calls = released = 0;
    clock_ns += 20000000000LL;
    tick();
    add_bool(0x3b001, 0);
    MkwVkProgressOp ops[3] = {op_travel("Market_Child", "Market_Entrance"), op_set(MKWVK_FLAG_BOOL, 0x3b001, 1)};
    /* an event is playing: it waits, and says so itself once, not the teleport's line every update */
    st64(EVENTS + 104, 0x12345678ull);
    int t = hos_oot_progress_apply(ops, 2);
    CHECK(t > 0);
    ticks(30);
    CHECK(nrequests == 0 && hos_oot_progress_state(t) == 0 && ev_is(""));
    CHECK(lines("cheats: teleport") == 0 && lines("progress: ") == 2);
    st64(EVENTS + 104, 0);
    tick();   /* (sent; the change after it follows at the next update) */
    CHECK(nrequests == 1 && hos_oot_progress_state(t) == 0 && ev_is(""));
    {
        const struct Request *r = &requests[0];
        CHECK(!strcmp(r->event, "Dm_SY_BancChangeGo") && r->n == 4);
        CHECK(!strcmp(req_text(r, "NextBanc"), "Market_Child") && !strcmp(req_text(r, "NextStartPos"), "Market_Entrance"));
        CHECK(!strcmp(req_text(r, "BootEventName"), "Dm_SY_BancChangeArrive") && r->type[3] == 4);
        CHECK(starter_calls == 1 && released == 2);
        CHECK(!strcmp((const char *)at(STRINGS), "Market_Child") && !strcmp((const char *)at(STRINGS + 128), "Market_Entrance") &&
              !strcmp((const char *)at(STRINGS + 256), "Dm_SY_BancChangeArrive"));
        CHECK(lines("cheats: teleport child to Market_Child at Market_Entrance (boot Dm_SY_BancChangeArrive, event Dm_SY_BancChangeGo, starter 1): request sent, result 0x1") == 1);
        CHECK(teleport.banc == NULL);   /* (the caller's string is not kept) */
    }
    tick();
    CHECK(ev_is("bool 0003b001 1\n") && hos_oot_progress_state(t) == 1 && nrequests == 1);
    drain();
    /* another within 8 s waits, and then stops after 120 updates (the teleport's own throttle) */
    ev[0] = 0;
    t = hos_oot_progress_apply(ops, 1);
    CHECK(t > 0);
    ticks(119);
    CHECK(hos_oot_progress_state(t) == 0 && nrequests == 1);
    tick();
    CHECK(hos_oot_progress_state(t) == 2 && nrequests == 1 && lines("cheats: teleport ignored") == 0);
    /* a map loading waits the same; and when it is over, with Link the adult, the travel is sent */
    clock_ns += 9000000000LL;
    tick();
    *at(find_entry(MGR + K_BOOL, 0x18, 0xef2b60c2u) + 0x16) = 1;
    t = hos_oot_progress_apply(ops, 1);
    CHECK(t > 0);
    ticks(40);
    CHECK(nrequests == 1 && hos_oot_progress_state(t) == 0);
    *at(find_entry(MGR + K_BOOL, 0x18, 0xef2b60c2u) + 0x16) = 0;
    *at(find_entry(MGR + K_BOOL, 0x18, 0xcea220d3u) + 0x16) = 0;
    said[0] = 0;
    tick();
    CHECK(nrequests == 2 && hos_oot_progress_state(t) == 1);
    CHECK(lines("cheats: teleport adult to Market_Child at Market_Entrance") == 1);
    /* the game's event manager is not there: it waits, quietly */
    clock_ns += 9000000000LL;
    tick();
    st64(EVENTMGR_SLOT, 0);
    t = hos_oot_progress_apply(ops, 1);
    CHECK(t > 0);
    ticks(10);
    CHECK(nrequests == 2 && hos_oot_progress_state(t) == 0 && lines("cheats: teleport unavailable") == 0);
    st64(EVENTMGR_SLOT, EVENTS_HOLDER), tick();
    CHECK(nrequests == 3 && hos_oot_progress_state(t) == 1);
    /* the request is the same all three times (the age only changes the log's word) */
    for (int i = 0; i < 3; i++) CHECK(!strcmp(requests[i].event, "Dm_SY_BancChangeGo") && requests[i].n == 4 && !strcmp(req_text(&requests[i], "NextBanc"), "Market_Child"));
}

static void gap(void) {
    /* a pause, a load or the title between Link's updates: a batch waiting is stopped, not carried over to another save */
    game_reset();
    tick();
    add_bool(0x4b001, 0);
    MkwVkProgressOp op = op_set(MKWVK_FLAG_BOOL, 0x4b001, 1);
    int t = hos_oot_progress_apply(&op, 1);
    CHECK(t > 0 && hos_oot_progress_state(t) == 0);
    clock_ns += 6000000000LL;   /* (nobody updates Link: the poll says so) */
    CHECK(hos_oot_progress_state(t) == 2);
    CHECK(hos_oot_progress_apply(&op, 1) == 0);   /* (and a new batch is refused while Link is not updated) */
    tick();
    CHECK(ev_is(""));
    t = hos_oot_progress_apply(&op, 1);
    CHECK(t > 0);
    clock_ns += 6000000000LL;   /* (or Link's next update comes after the gap: nothing is applied) */
    tick();
    CHECK(ev_is("") && hos_oot_progress_state(t) == 2);
    tick();
    CHECK(ev_is(""));
    t = hos_oot_progress_apply(&op, 1);
    CHECK(t > 0 && finish(t) == 1 && ev_is("bool 0004b001 1\n"));
}

static void tickets(void) {
    game_reset();
    tick();
    add_bool(0x5b001, 0);
    MkwVkProgressOp op = op_set(MKWVK_FLAG_BOOL, 0x5b001, 1);
    progress.ticket = INT_MAX - 1;
    const int t = hos_oot_progress_apply(&op, 1);
    CHECK(t == INT_MAX && finish(t) == 1);
    int u = hos_oot_progress_apply(&op, 1);
    CHECK(u == 1 && finish(u) == 1 && hos_oot_progress_state(INT_MAX) == -1);
    u = hos_oot_progress_apply(&op, 1);
    CHECK(u == 2 && finish(u) == 1);
}

static void logs(void) {
    game_reset();
    tick();
    add_bool(0x6b001, 0), add_int(0x6b002, 0);
    const uint64_t keys[] = {6};
    const uint8_t live[] = {0};
    set_keys(keys, live, 1);
    MkwVkProgressOp ops[4] = {op_set(MKWVK_FLAG_BOOL, 0x6b001, 1), op_set(MKWVK_FLAG_INT, 0x6b002, -2), op_set(MKWVK_FLAG_KEY64, 6, 1),
                              op_set(MKWVK_FLAG_INT, 0x6b999, 1)};
    put_env("HOS_OOT_TRACE_PROGRESS", NULL);
    said[0] = 0;
    int t = hos_oot_progress_apply(ops, 4);
    CHECK(t > 0 && finish(t) == 1);
    CHECK(lines("progress: op ") == 0 && lines("progress: ") >= 2 && lines("progress: ") <= 6);
    CHECK(!strstr(said, "6b001") && !strstr(said, "6b002"));   /* (a hash is not logged without the trace) */
    put_env("HOS_OOT_TRACE_PROGRESS", "0");
    said[0] = 0;
    t = hos_oot_progress_apply(ops, 4);
    CHECK(t > 0 && finish(t) == 1 && lines("progress: op ") == 0);
    put_env("HOS_OOT_TRACE_PROGRESS", "1");
    said[0] = 0;
    t = hos_oot_progress_apply(ops, 4);
    CHECK(t > 0 && finish(t) == 1 && lines("progress: op ") == 4);
    CHECK(strstr(said, "6b001") && strstr(said, "6b002") && strstr(said, "6b999"));   /* (the trace names a flag by its hash) */
    put_env("HOS_OOT_TRACE_PROGRESS", NULL);
    /* a refusal said again and again is rate-limited, and what was left out is counted when the window is over */
    st64(POUCH_SLOT, 0);
    said[0] = 0;
    for (int i = 0; i < 200; i++) CHECK(hos_oot_progress_apply(ops, 4) == 0);
    CHECK(lines("progress: ") >= 1 && lines("progress: ") <= 40);
    clock_ns += 11000000000LL;
    tick();
    said[0] = 0;
    CHECK(hos_oot_progress_apply(ops, 4) == 0);
    CHECK(lines("progress: ") == 2 && strstr(said, "left out"));
    st64(POUCH_SLOT, POUCH);
}

/* the table's teleports: every destination and both ages build the request they always did, with the log line they had */
static void table(void) {
    game_reset();
    add_bool(0xcea220d3u, 1), add_bool(0xef2b60c2u, 0);
    nrequests = starter_calls = released = 0;
    const int rows = (int)(sizeof oot_destinations / sizeof oot_destinations[0]);
    CHECK(rows > 20);
    int none_child = -1;
    for (int i = 0; i < rows; i++)
        for (int age = 0; age < 2; age++) {   /* (0 child, 1 adult) */
            const OotDestination *d = &oot_destinations[i];
            const char *banc = age ? d->adult_banc : d->child_banc, *start = age ? d->adult_start : d->child_start;
            const char *boot = age ? d->adult_boot : d->child_boot;
            clock_ns += 9000000000LL;
            *at(find_entry(MGR + K_BOOL, 0x18, 0xcea220d3u) + 0x16) = (uint8_t)!age;
            said[0] = 0;
            const int before = nrequests, starters = starter_calls;
            const int sent = oot_teleport(&c, ACTOR, (unsigned)i);
            CHECK(!memcmp(&c, &original, sizeof c));
            if (!banc) {
                CHECK(!sent && nrequests == before && teleport.banc == NULL);
                char line[100];
                snprintf(line, sizeof line, "cheats: teleport %d has no child map\n", i);
                CHECK(!strcmp(said, line) && !strcmp(teleport.why, "this destination has no map for the child"));
                none_child = i;
                continue;
            }
            CHECK(sent == 1 && nrequests == before + 1 && starter_calls == starters + 1);
            const struct Request *r = &requests[nrequests - 1];
            CHECK(!strcmp(r->event, "Dm_SY_BancChangeGo") && r->n == 4);
            CHECK(r->type[0] == 1 && !strcmp(r->name[0], "NextBanc") && !strcmp(r->text[0], banc));
            CHECK(r->type[1] == 1 && !strcmp(r->name[1], "NextStartPos") && !strcmp(r->text[1], start));
            CHECK(r->type[2] == 1 && !strcmp(r->name[2], "BootEventName") && !strcmp(r->text[2], boot));
            CHECK(r->type[3] == 4 && !strcmp(r->name[3], "IsCheckAir") && r->value[3] == 0);
            CHECK(teleport.banc == banc && teleport.requested_at == clock_ns && teleport.check_at == clock_ns + 1500000000LL);
            char line[400];
            snprintf(line, sizeof line, "cheats: teleport %s to %s at %s (boot %s, event Dm_SY_BancChangeGo, starter 1): request sent, result 0x1\n",
                     age ? "adult" : "child", banc, start, boot);
            CHECK(!strcmp(said, line));
        }
    CHECK(none_child >= 0);
    /* the travel sends the request the table's row sends for the same three names */
    {
        const OotDestination *d = &oot_destinations[0];
        clock_ns += 9000000000LL;
        *at(find_entry(MGR + K_BOOL, 0x18, 0xcea220d3u) + 0x16) = 1;
        CHECK(oot_teleport(&c, ACTOR, 0) == 1);
        clock_ns += 9000000000LL;
        CHECK(oot_travel(&c, ACTOR, d->child_banc, d->child_start, d->child_boot) == 1);
        const struct Request *a = &requests[nrequests - 2], *b = &requests[nrequests - 1];
        CHECK(!strcmp(a->event, b->event) && a->n == b->n);
        for (int i = 0; i < a->n; i++) {
            CHECK(a->type[i] == b->type[i] && !strcmp(a->name[i], b->name[i]));
            if (a->type[i] == 1) CHECK(!strcmp(a->text[i], b->text[i]));
            else CHECK(a->value[i] == b->value[i]);
        }
        CHECK(!memcmp(&c, &original, sizeof c));
    }
    /* the refusals, as they were said; the travel makes the same checks and says nothing */
    clock_ns += 9000000000LL;
    said[0] = 0;
    CHECK(oot_teleport(&c, ACTOR, 100000) == 0 && !strcmp(teleport.why, "no such destination") && said[0] == 0);
    CHECK(oot_teleport(&c, ACTOR, 1) == 1);
    clock_ns += 1000000000LL;
    said[0] = 0;
    CHECK(oot_teleport(&c, ACTOR, 1) == 0 && !strcmp(said, "cheats: teleport ignored, a request is still in progress\n") &&
          !strcmp(teleport.why, "another teleport is still in progress (one every 8 s)"));
    said[0] = 0;
    teleport.why = NULL;
    CHECK(oot_travel(&c, ACTOR, "Aa", "Bb", "Cc") == 0 && said[0] == 0 && teleport.banc == NULL &&
          !strcmp(teleport.why, "another teleport is still in progress (one every 8 s)"));
    clock_ns += 9000000000LL;
    st64(EVENTS + 104, 7);
    said[0] = 0;
    CHECK(oot_teleport(&c, ACTOR, 1) == 0 && !strcmp(said, "cheats: teleport waits until the current event ends\n") &&
          !strcmp(teleport.why, "an event is playing (a cutscene, a map change's)"));
    said[0] = 0;
    CHECK(oot_travel(&c, ACTOR, "Aa", "Bb", "Cc") == 0 && said[0] == 0 && !strcmp(teleport.why, "an event is playing (a cutscene, a map change's)"));
    st64(EVENTS + 104, 0);
    *at(find_entry(MGR + K_BOOL, 0x18, 0xef2b60c2u) + 0x16) = 1;
    said[0] = 0;
    CHECK(oot_teleport(&c, ACTOR, 1) == 0 && !strcmp(said, "cheats: teleport ignored while a map loads\n") && !strcmp(teleport.why, "a map is loading"));
    said[0] = 0;
    CHECK(oot_travel(&c, ACTOR, "Aa", "Bb", "Cc") == 0 && said[0] == 0 && !strcmp(teleport.why, "a map is loading"));
    *at(find_entry(MGR + K_BOOL, 0x18, 0xef2b60c2u) + 0x16) = 0;
    have_make_arg = 0;
    said[0] = 0;
    CHECK(oot_teleport(&c, ACTOR, 1) == 0 && !strcmp(said, "cheats: teleport unavailable (event manager 0x84050000)\n") &&
          !strcmp(teleport.why, "the game's event manager is not there yet"));
    said[0] = 0;
    CHECK(oot_travel(&c, ACTOR, "Aa", "Bb", "Cc") == 0 && said[0] == 0 && !strcmp(teleport.why, "the game's event manager is not there yet"));
    have_make_arg = 1;
    CHECK(!memcmp(&c, &original, sizeof c));
}

/* The debug inventory's song unlock (oot_inventory_edit -> oot_gamedata_set_bool) writes a Bool directly. The game's autosave keeps
   what the SAVED copy (the byte after the live one) holds: a song unlocked by the live byte alone read as learned in the running
   game and was not in the file (ClearedSave, hold 1: 5 of 12 songs). Both copies are written, and nothing else of the entry */
static void bool_both_copies(void) {
    game_reset();
    add_bool(0x01c20002u, 0);
    add_bool(0xb492ac33u, 1);
    const uint64_t song = find_entry(MGR + K_BOOL, 0x18, 0x01c20002u), other = find_entry(MGR + K_BOOL, 0x18, 0xb492ac33u);
    CHECK(song && other);
    *at(song + 0x17) = 0, *at(other + 0x17) = 1;
    unsigned char around[0x18];
    memcpy(around, at(song), sizeof around);
    CHECK(oot_gamedata_set_bool(&c, 0x01c20002u, 1) == 1);
    CHECK(*at(song + 0x16) == 1 && *at(song + 0x17) == 1);
    for (unsigned i = 0; i < sizeof around; i++)
        if (i != 0x16 && i != 0x17) CHECK(*at(song + i) == around[i]);
    CHECK(*at(other + 0x16) == 1 && *at(other + 0x17) == 1);
    CHECK(oot_gamedata_set_bool(&c, 0x01c20002u, 0) == 1);
    CHECK(*at(song + 0x16) == 0 && *at(song + 0x17) == 0);
    CHECK(*at(other + 0x16) == 1 && *at(other + 0x17) == 1);
    CHECK(oot_gamedata_set_bool(&c, 0xdeadbeefu, 1) == 0);   /* (a flag the game does not have) */
    CHECK(!memcmp(&c, &original, sizeof c));
}

int main(void) {
    for (unsigned i = 0; i < 32; i++) c.x[i] = 0x12340000ULL + i;
    c.x[31] = STACK_TOP;
    original = c;
    put_env("HOS_OOT_TELEPORT_EVENT", NULL), put_env("HOS_OOT_TELEPORT_STARTER", NULL), put_env("HOS_OOT_TRACE_PROGRESS", NULL);
    reads(), search(), window();
    refusals(), order_and_pace(), ring_full(), give_up(), skips_and_setters(), pouch(), travel(), gap(), tickets(), logs();
    table(), bool_both_copies();
    puts("PASS: flags read, changes applied in order through the game's setters, travel and the table's teleports");
    return 0;
}
'''


def need(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def code(text):   # (comments out: they hold ; and ,)
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def wiring(source, backend, api, host):
    need("#include \"oot_progress.h\"" in source, "host/hos_main.c does not include oot_progress.h")
    cheats = block(source, "static void oot_update_player_cheats(Ctx *c, uint64_t actor, uint64_t components) {")
    dispatch = cheats.index("oot_set_time(c, action - 100);")
    hook = cheats.index("hos_oot_progress_update(c, actor, now, &oot_progress_game);")
    early = cheats.index("if (!flying && action != 2 && action != 3) return;")
    need(dispatch < hook < early, "the progress update is not right after the action dispatch, before the flight's early return")
    need("static const OotProgressHooks oot_progress_game = {oot_pouch_change, oot_travel};" in source,
         "the update is not given oot_pouch_change and oot_travel")
    need('env_on("HOS_OOT_TRACE_PROGRESS")' in host, "no HOS_OOT_TRACE_PROGRESS switch read with env_on")
    # (host/rx_backend.c fills MkwVkHost by position: the three calls come after the version 33 calls (rumble_test and the nfc_* ones), which follow the performance sample's perf_tracking, and after the version 34 call ab_frame; other versions' calls may sit between ab_frame and them)
    decls = [d.strip() for d in code(between(api, "typedef struct MkwVkHost {", "} MkwVkHost;")).split("{", 1)[1].split(";")]
    fields = [re.search(r"\(\*(\w+)\)", d).group(1) if "(*" in d else d.split()[-1] for d in decls if d]
    table = [v.strip() for v in code(between(backend, "static const MkwVkHost vk_host = {", "};")).split("{", 1)[1].split(",")]
    table = [v for v in table if v]
    need(len(fields) == len(table), "MkwVkHost has %d members and vk_host %d values" % (len(fields), len(table)))
    first = fields.index("progress_read")
    need(first > fields.index("ab_frame") and fields[first:first + 3] == ["progress_read", "progress_apply", "progress_state"], "the progress calls are not read, apply, state after ab_frame, the last earlier call")
    need(table[first:first + 3] == ["host_progress_read", "host_progress_apply", "host_progress_state"], "vk_host does not have the three progress calls at their slots")
    for name in ("read", "apply", "state"):
        wrapper = block(backend, "static int host_progress_%s(" % name)
        need("hos_oot_progress_%s(" % name in wrapper, "host_progress_%s does not call hos_oot_progress_%s" % (name, name))
    need('#include "oot_progress.h"' in backend, "host/rx_backend.c does not include oot_progress.h")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()

    source = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    backend = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    host = (ROOT / "host" / "oot_progress.c").read_text(encoding="utf-8")
    wiring(source, backend, api, host)

    # (the teleport as hos_main.c has it: the table, then from the game data's holder to the age toggle)
    table = between(source, "typedef struct {\n    const char *child_banc", "#define OOT_AGE_ACTION")
    teleport = between(source, "#define OOT_GAMEDATA_SLOT", "/* Age toggle:")
    body = "".join(line for line in host.splitlines(keepends=True) if not line.startswith("#include"))
    with tempfile.TemporaryDirectory(prefix="oot-progress-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture"
        c.write_text(HEAD + table + "\n" + teleport + "\n" + body + MAIN, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-D_CRT_SECURE_NO_WARNINGS",
                        "-I" + str(ROOT), "-I" + str(ROOT / "host"), str(c), "-o", str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    if result.returncode:
        raise SystemExit("test_oot_progress_host: the fixture stopped with %d" % result.returncode)
    print("PASS: the progress editor's host side")


if __name__ == "__main__":
    main()
